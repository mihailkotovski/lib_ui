#include "opex/opex_input_animator.h"

#include "base/flat_map.h"
#include "styles/palette.h"
#include "ui/painter.h"
#include "ui/style/style_core_scale.h"

#include <QtCore/QEvent>
#include <QtCore/QTextBoundaryFinder>
#include <QtCore/QtMath>
#include <QtGui/QAbstractTextDocumentLayout>
#include <QtGui/QFontMetricsF>
#include <QtGui/QPaintEvent>
#include <QtGui/QPainterPath>
#include <QtGui/QTextBlock>
#include <QtGui/QTextCursor>
#include <QtGui/QTextDocument>
#include <QtGui/QTextLayout>
#include <QtWidgets/QAbstractScrollArea>
#include <QtWidgets/QApplication>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QScrollBar>
#include <QtWidgets/QStyle>
#include <QtWidgets/QStyleOptionFrame>
#include <QtWidgets/QTextEdit>

#include <algorithm>
#include <cmath>

namespace Opex {
namespace {

constexpr auto kMaxAnimatingGlyphs = 80;
constexpr auto kMaxAnimatedPasteLength = 80;
constexpr auto kBlinkPeriodMs = crl::time(1000);
constexpr auto kBlinkHoldMs = crl::time(300);
constexpr auto kBlinkFadeMs = crl::time(200);
constexpr auto kRainbowPeriodMs = crl::time(4000);
constexpr auto kRainbowStepMs = crl::time(50);
constexpr auto kMaxBlurSigmaDip = 2.8;
constexpr auto kSlideDistanceDip = 14.;
constexpr auto kRotateDegrees = -15.;
constexpr auto kBlockCaretAlpha = 0.38;
constexpr auto kPi = 3.14159265358979323846;

[[nodiscard]] int MaxBlurPadLogical() {
	const auto scaleFactor = style::Scale() / 100.;
	return int(std::ceil(kMaxBlurSigmaDip * 2.5 * scaleFactor)) + 6;
}

[[nodiscard]] float64 Clamp01(float64 v) {
	return std::clamp(v, 0., 1.);
}

[[nodiscard]] float64 SmoothStep(float64 t) {
	t = Clamp01(t);
	return t * t * (3. - 2. * t);
}

[[nodiscard]] float64 BounceOut(float64 t) {
	constexpr auto n1 = 7.5625;
	constexpr auto d1 = 2.75;
	if (t < 1. / d1) {
		return n1 * t * t;
	} else if (t < 2. / d1) {
		t -= 1.5 / d1;
		return n1 * t * t + 0.75;
	} else if (t < 2.5 / d1) {
		t -= 2.25 / d1;
		return n1 * t * t + 0.9375;
	}
	t -= 2.625 / d1;
	return n1 * t * t + 0.984375;
}

[[nodiscard]] float64 ApplyEasing(int mode, float64 t) {
	t = Clamp01(t);
	switch (static_cast<TextAnimEasing>(mode)) {
	case TextAnimEasing::Linear:
		return t;
	case TextAnimEasing::Smooth: {
		const auto inv = 1. - t;
		return 1. - inv * inv * inv;
	}
	case TextAnimEasing::Overshoot: {
		constexpr auto c1 = 1.70158;
		constexpr auto c3 = c1 + 1.;
		const auto u = t - 1.;
		return 1. + c3 * u * u * u + c1 * u * u;
	}
	case TextAnimEasing::Elastic: {
		if (t <= 0. || t >= 1.) {
			return t;
		}
		return std::pow(2., -10. * t)
			* std::sin((t * 10. - 0.75) * (2. * kPi / 3.))
			+ 1.;
	}
	case TextAnimEasing::Bounce:
		return BounceOut(t);
	case TextAnimEasing::Soft:
	default: {
		const auto inv = 1. - t;
		return 1. - inv * inv * inv * inv * inv;
	}
	}
}

[[nodiscard]] float64 ApplyPop(int mode, float64 t) {
	const auto popMode = (mode == int(TextAnimEasing::Elastic)
		|| mode == int(TextAnimEasing::Bounce))
		? mode
		: int(TextAnimEasing::Overshoot);
	return std::max(0., ApplyEasing(popMode, t));
}

[[nodiscard]] QColor RainbowColor(const QColor &base, crl::time now) {
	auto h = qreal(0);
	auto s = qreal(0);
	auto v = qreal(0);
	auto a = qreal(1);
	base.getHsvF(&h, &s, &v, &a);
	const auto hue = float64(now % kRainbowPeriodMs) / float64(kRainbowPeriodMs);
	return QColor::fromHsvF(
		std::clamp(hue, 0., 0.9999),
		std::max(s, qreal(0.6)),
		std::max(v, qreal(0.8)),
		a);
}

[[nodiscard]] QImage FastGaussianBlurPremultiplied(
		const QImage &src,
		float64 sigma) {
	if (src.isNull() || sigma < 0.25) {
		return src;
	}
	const auto w = src.width();
	const auto h = src.height();
	if (w <= 1 || h <= 1) {
		return src;
	}
	const auto radius = std::clamp(
		int(std::ceil(sigma * 2.5)),
		1,
		std::min(24, std::max(w, h) - 1));

	const auto kSize = radius * 2 + 1;
	uint32_t weights[49];
	double wf[49];
	auto sumF = 0.;
	const auto invTwoSigmaSq = 1. / (2. * sigma * sigma);
	for (auto i = -radius; i <= radius; ++i) {
		const auto v = std::exp(-float64(i * i) * invTwoSigmaSq);
		wf[i + radius] = v;
		sumF += v;
	}
	auto sumI = uint32_t(0);
	for (auto i = 0; i < kSize; ++i) {
		const auto wi = uint32_t(std::max(0L, std::lround((wf[i] / sumF) * 65536.)));
		weights[i] = wi;
		sumI += wi;
	}
	if (sumI < 65536) {
		weights[radius] += (65536 - sumI);
	} else if (sumI > 65536 && weights[radius] >= (sumI - 65536)) {
		weights[radius] -= (sumI - 65536);
	}

	static auto tmp = std::vector<uint32_t>();
	const auto pixelCount = size_t(w) * size_t(h);
	if (tmp.size() < pixelCount) {
		tmp.resize(pixelCount);
	}

	const auto input = (src.format() == QImage::Format_ARGB32_Premultiplied)
		? src
		: src.convertToFormat(QImage::Format_ARGB32_Premultiplied);
	auto dst = QImage(w, h, QImage::Format_ARGB32_Premultiplied);
	dst.setDevicePixelRatio(src.devicePixelRatio());

	for (auto y = 0; y < h; ++y) {
		const auto row = reinterpret_cast<const uint32_t*>(input.constScanLine(y));
		auto outRow = tmp.data() + size_t(y) * size_t(w);
		for (auto x = 0; x < w; ++x) {
			uint32_t sa = 32768;
			uint32_t sr = 32768;
			uint32_t sg = 32768;
			uint32_t sb = 32768;
			const auto kStart = std::max(-radius, -x);
			const auto kEnd = std::min(radius, w - 1 - x);
			for (auto k = kStart; k <= kEnd; ++k) {
				const auto px = row[x + k];
				if (!px) {
					continue;
				}
				const auto wt = weights[k + radius];
				sa += ((px >> 24) & 0xFF) * wt;
				sr += ((px >> 16) & 0xFF) * wt;
				sg += ((px >> 8) & 0xFF) * wt;
				sb += (px & 0xFF) * wt;
			}
			outRow[x] = ((sa >> 16) << 24)
				| ((sr >> 16) << 16)
				| ((sg >> 16) << 8)
				| (sb >> 16);
		}
	}

	for (auto y = 0; y < h; ++y) {
		auto outRow = reinterpret_cast<uint32_t*>(dst.scanLine(y));
		const auto kStart = std::max(-radius, -y);
		const auto kEnd = std::min(radius, h - 1 - y);
		for (auto x = 0; x < w; ++x) {
			uint32_t sa = 32768;
			uint32_t sr = 32768;
			uint32_t sg = 32768;
			uint32_t sb = 32768;
			for (auto k = kStart; k <= kEnd; ++k) {
				const auto px = tmp[size_t(y + k) * size_t(w) + size_t(x)];
				if (!px) {
					continue;
				}
				const auto wt = weights[k + radius];
				sa += ((px >> 24) & 0xFF) * wt;
				sr += ((px >> 16) & 0xFF) * wt;
				sg += ((px >> 8) & 0xFF) * wt;
				sb += (px & 0xFF) * wt;
			}
			outRow[x] = ((sa >> 16) << 24)
				| ((sr >> 16) << 16)
				| ((sg >> 16) << 8)
				| (sb >> 16);
		}
	}
	return dst;
}

void EnsureTextGlyphImage(AnimatingGlyph &glyph, qreal dpr) {
	if (!glyph.sharpImage.isNull() && qFuzzyCompare(glyph.imageDpr, dpr)) {
		return;
	}
	if (glyph.text.isEmpty() || glyph.rect.isEmpty()) {
		return;
	}
	const auto pad = MaxBlurPadLogical();
	const auto logicalW = int(std::ceil(glyph.rect.width())) + pad * 2;
	const auto logicalH = int(std::ceil(glyph.rect.height())) + pad * 2;
	if (logicalW <= 0 || logicalH <= 0) {
		return;
	}
	auto img = QImage(
		int(std::ceil(logicalW * dpr)),
		int(std::ceil(logicalH * dpr)),
		QImage::Format_ARGB32_Premultiplied);
	img.setDevicePixelRatio(dpr);
	img.fill(Qt::transparent);
	{
		auto gp = QPainter(&img);
		gp.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing);
		gp.setFont(glyph.font);
		gp.setPen(glyph.color);
		gp.drawText(
			QPointF(pad, pad + (glyph.baseline - glyph.rect.top())),
			glyph.text);
	}
	glyph.sharpImage = std::move(img);
	glyph.blurredImage = QImage();
	glyph.imageDpr = dpr;
	glyph.imagePad = pad;
	glyph.cachedBlurKey = -1;
}

[[nodiscard]] const QImage &GetBlurredGlyphImage(
		AnimatingGlyph &glyph,
		float64 clamped,
		qreal dpr) {
	const auto scaleFactor = style::Scale() / 100.;
	const auto sigmaPx = (1. - clamped) * kMaxBlurSigmaDip * scaleFactor * dpr;
	const auto blurKey = int(std::lround(sigmaPx * 4.));
	if (blurKey <= 0) {
		return glyph.sharpImage;
	}
	if (glyph.cachedBlurKey != blurKey || glyph.blurredImage.isNull()) {
		glyph.blurredImage = FastGaussianBlurPremultiplied(
			glyph.sharpImage,
			blurKey * 0.25);
		glyph.cachedBlurKey = blurKey;
	}
	return glyph.blurredImage;
}

struct CharRange {
	int start = 0;
	int end = 0;
};

[[nodiscard]] std::vector<CharRange> CollectHiddenTextRanges(
		const std::vector<AnimatingGlyph> &glyphs) {
	auto ranges = std::vector<CharRange>();
	ranges.reserve(glyphs.size());
	for (const auto &g : glyphs) {
		if (!g.isEmoji && g.start < g.end) {
			ranges.push_back({ g.start, g.end });
		}
	}
	if (ranges.size() <= 1) {
		return ranges;
	}
	std::sort(ranges.begin(), ranges.end(), [](const CharRange &a, const CharRange &b) {
		return a.start < b.start;
	});
	auto merged = std::vector<CharRange>();
	merged.reserve(ranges.size());
	for (const auto &r : ranges) {
		if (!merged.empty() && r.start <= merged.back().end) {
			merged.back().end = std::max(merged.back().end, r.end);
		} else {
			merged.push_back(r);
		}
	}
	return merged;
}

[[nodiscard]] QRect ComputeGlyphsDirtyRect(
		const std::vector<AnimatingGlyph> &glyphs,
		const QPoint &originInOverlay,
		const TextAnimationConfig &config,
		crl::time now) {
	if (glyphs.empty()) {
		return QRect();
	}
	const auto duration = float64(std::max(1, config.durationMs));
	const auto slideDist = config.slide
		? style::ConvertScaleExact(kSlideDistanceDip)
		: 0.;
	const auto scaleFactor = style::Scale() / 100.;
	const auto extraTransform = (config.scale || config.rotate) ? 10. : 4.;
	auto unionRect = QRectF();

	for (const auto &g : glyphs) {
		if (g.rect.isEmpty()) {
			return QRect();
		}
		const auto t = Clamp01(float64(now - g.startTime) / duration);
		auto r = g.rect;
		if (g.isEmoji) {
			const auto pop = std::max(1.0, ApplyPop(config.easing, t));
			const auto pad = std::max(r.width(), r.height()) * (pop - 1.) * 0.6 + extraTransform;
			r = r.adjusted(-pad, -pad, pad, pad);
		} else {
			const auto eased = ApplyEasing(config.easing, t);
			const auto clamped = Clamp01(eased);
			if (slideDist != 0.) {
				r.translate(0., -slideDist * (1. - eased));
			}
			const auto blurReach = (config.blur && clamped < 1.)
				? (std::ceil((1. - clamped) * kMaxBlurSigmaDip * 2.5 * scaleFactor) + 6.)
				: 5.;
			const auto pad = blurReach + extraTransform;
			r = r.adjusted(-pad, -pad, pad, pad);
		}
		unionRect = unionRect.isEmpty() ? r : unionRect.united(r);
	}
	if (unionRect.isEmpty()) {
		return QRect();
	}
	return unionRect.translated(originInOverlay).toAlignedRect();
}

struct TextDiff {
	int pos = 0;
	int removed = 0;
	int added = 0;
};

[[nodiscard]] TextDiff ComputeTextDiff(
		const QString &oldText,
		const QString &newText) {
	const auto oldLen = oldText.size();
	const auto newLen = newText.size();
	const auto minLen = std::min(oldLen, newLen);

	auto prefix = 0;
	while (prefix < minLen && oldText.at(prefix) == newText.at(prefix)) {
		++prefix;
	}

	auto suffix = 0;
	const auto maxSuffix = minLen - prefix;
	while (suffix < maxSuffix
		&& oldText.at(oldLen - 1 - suffix) == newText.at(newLen - 1 - suffix)) {
		++suffix;
	}

	return {
		.pos = prefix,
		.removed = oldLen - prefix - suffix,
		.added = newLen - prefix - suffix,
	};
}

[[nodiscard]] int SnapGraphemeFloor(
		QTextBoundaryFinder &finder,
		int pos,
		int length) {
	pos = std::clamp(pos, 0, length);
	if (pos <= 0 || pos >= length) {
		return pos;
	}
	finder.setPosition(pos);
	if (finder.isAtBoundary()) {
		return pos;
	}
	const auto prev = finder.toPreviousBoundary();
	return (prev >= 0) ? prev : 0;
}

[[nodiscard]] int SnapGraphemeCeil(
		QTextBoundaryFinder &finder,
		int pos,
		int length) {
	pos = std::clamp(pos, 0, length);
	if (pos <= 0 || pos >= length) {
		return pos;
	}
	finder.setPosition(pos);
	if (finder.isAtBoundary()) {
		return pos;
	}
	const auto next = finder.toNextBoundary();
	return (next >= 0) ? next : length;
}

[[nodiscard]] bool IsBlankCluster(const QString &text, int start, int end) {
	for (auto i = start; i < end; ++i) {
		const auto ch = text.at(i);
		if (!ch.isSpace()
			&& ch != QChar::ParagraphSeparator
			&& ch != QChar::LineSeparator) {
			return false;
		}
	}
	return true;
}

[[nodiscard]] base::flat_map<const QLineEdit*, LineEditAnimator*> &LineEditRegistry() {
	static auto registry = base::flat_map<const QLineEdit*, LineEditAnimator*>();
	return registry;
}

struct OverflowMargins {
	int top = 0;
	int bottom = 0;
	int left = 0;
	int right = 0;
};

[[nodiscard]] OverflowMargins ComputeOverflowMargins(
		const TextAnimationConfig &config) {
	const auto pad = config.blur ? MaxBlurPadLogical() : 5;
	const auto slide = config.slide
		? int(std::ceil(style::ConvertScaleExact(kSlideDistanceDip)))
		: 0;
	const auto extraTransform = (config.scale || config.rotate) ? 8 : 2;
	return {
		.top = slide + pad + extraTransform,
		.bottom = std::max(pad, int(std::ceil(slide * 0.35))) + extraTransform,
		.left = pad + extraTransform,
		.right = pad + extraTransform,
	};
}

struct OverlayHost {
	QWidget *host = nullptr;
	QWidget *branch = nullptr;
};

[[nodiscard]] int ComputeOverflowDeficit(
		const QRect &contentInHost,
		const QSize &hostSize,
		const OverflowMargins &overflow) {
	const auto needTop = std::max(0, overflow.top - contentInHost.top());
	const auto bottomSpace = hostSize.height()
		- (contentInHost.top() + contentInHost.height());
	const auto needBottom = std::max(0, overflow.bottom - bottomSpace);
	const auto needLeft = std::max(0, overflow.left - contentInHost.left());
	const auto rightSpace = hostSize.width()
		- (contentInHost.left() + contentInHost.width());
	const auto needRight = std::max(0, overflow.right - rightSpace);
	return needTop * 4 + needBottom + needLeft + needRight;
}

[[nodiscard]] OverlayHost FindOverlayHost(
		not_null<QWidget*> sourceWidget,
		const QRect &sourceContentRect,
		not_null<QWidget*> startChild,
		const OverflowMargins &overflow,
		int initialDeficit) {
	auto best = OverlayHost();
	auto bestDeficit = initialDeficit;

	auto *branch = startChild.get();
	auto *host = branch->parentWidget();
	while (host) {
		const auto topLeft = sourceWidget->mapTo(
			host,
			sourceContentRect.topLeft());
		const auto contentInHost = QRect(topLeft, sourceContentRect.size());
		const auto deficit = ComputeOverflowDeficit(
			contentInHost,
			host->size(),
			overflow);
		if (deficit < bestDeficit) {
			bestDeficit = deficit;
			best = { host, branch };
		}
		const auto bottomSpace = host->height()
			- (contentInHost.top() + contentInHost.height());
		const auto rightSpace = host->width()
			- (contentInHost.left() + contentInHost.width());
		if (bestDeficit == 0
			|| (best.host
				&& contentInHost.top() >= overflow.top
				&& contentInHost.left() >= overflow.left
				&& rightSpace >= overflow.right
				&& bottomSpace >= 8)) {
			break;
		}
		if (host->isWindow()) {
			break;
		}
		auto *nextParent = host->parentWidget();
		if (!nextParent) {
			break;
		}
		if (const auto scroll = qobject_cast<QAbstractScrollArea*>(nextParent)) {
			if (scroll->viewport() == host) {
				break;
			}
		}
		branch = host;
		host = nextParent;
	}
	return best;
}

void StackOverlayAbove(
		not_null<QWidget*> overlay,
		not_null<QWidget*> host,
		not_null<QWidget*> branch) {
	if (overlay->parentWidget() != host || branch->parentWidget() != host) {
		return;
	}
	const auto &children = host->children();
	auto seenBranch = false;
	auto alreadyRightAbove = false;
	QWidget *nextSibling = nullptr;
	for (auto *obj : children) {
		auto *w = qobject_cast<QWidget*>(obj);
		if (!w) {
			continue;
		}
		if (w == branch) {
			seenBranch = true;
			continue;
		}
		if (!seenBranch) {
			continue;
		}
		if (w == overlay) {
			alreadyRightAbove = true;
			break;
		}
		nextSibling = w;
		break;
	}
	if (alreadyRightAbove) {
		return;
	}
	if (nextSibling) {
		overlay->stackUnder(nextSibling);
	} else {
		overlay->raise();
	}
}

struct LineEditLayoutMetrics {
	QRect contentRect;
	QRect lineRect;
	QPointF topLeft;
	qreal lineHeight = 1.;
	qreal fontSize = 14.;
	int widthUsed = 1;
};

void BuildLineEditLayout(
		not_null<const QLineEdit*> edit,
		const QString &text,
		const QMargins &textMargins,
		QTextLayout &layout,
		QTextLine &line,
		LineEditLayoutMetrics &metrics,
		int &hscroll,
		bool updateHscroll) {
	metrics.contentRect = edit->rect().marginsRemoved(textMargins);
	if (metrics.contentRect.width() <= 0 || metrics.contentRect.height() <= 0) {
		return;
	}

	auto opt = layout.textOption();
	opt.setTextDirection(edit->layoutDirection());
	opt.setFlags(QTextOption::IncludeTrailingSpaces);
	layout.setTextOption(opt);
	layout.beginLayout();
	line = layout.createLine();
	layout.endLayout();

	const auto fm = QFontMetrics(edit->font());
	const auto fmHeight = std::max(
		fm.boundingRect(text).height(),
		fm.height());

	const auto va = QStyle::visualAlignment(
		edit->layoutDirection(),
		edit->alignment());
	auto vscroll = 0;
	switch (va & Qt::AlignVertical_Mask) {
	case Qt::AlignBottom:
		vscroll = metrics.contentRect.y() + metrics.contentRect.height() - fmHeight - 1;
		break;
	case Qt::AlignTop:
		vscroll = metrics.contentRect.y() + 1;
		break;
	default:
		vscroll = metrics.contentRect.y() + (metrics.contentRect.height() - fmHeight + 1) / 2;
		break;
	}
	metrics.lineRect = QRect(
		metrics.contentRect.x(),
		vscroll,
		metrics.contentRect.width(),
		fmHeight);

	const auto cursorPos = std::clamp(edit->cursorPosition(), 0, text.size());
	const auto cix = line.isValid() ? int(std::lround(line.cursorToX(cursorPos))) : 0;
	metrics.widthUsed = line.isValid() ? (int(std::lround(line.naturalTextWidth())) + 1) : 1;

	if (updateHscroll) {
		if (metrics.widthUsed <= metrics.lineRect.width()) {
			switch (va & ~(Qt::AlignAbsolute | Qt::AlignVertical_Mask)) {
			case Qt::AlignRight:
				hscroll = metrics.widthUsed - metrics.lineRect.width() + 1;
				break;
			case Qt::AlignHCenter:
				hscroll = (metrics.widthUsed - metrics.lineRect.width()) / 2;
				break;
			default:
				hscroll = 0;
				break;
			}
		} else if (cix - hscroll >= metrics.lineRect.width()) {
			hscroll = cix - metrics.lineRect.width() + 1;
		} else if (cix - hscroll < 0 && hscroll < metrics.widthUsed) {
			hscroll = cix;
		} else if (metrics.widthUsed - hscroll < metrics.lineRect.width()) {
			hscroll = metrics.widthUsed - metrics.lineRect.width() + 1;
		} else {
			hscroll = std::max(0, hscroll);
		}
	}

	const auto lineAscent = line.isValid() ? int(std::lround(line.ascent())) : fm.ascent();
	metrics.topLeft = QPointF(
		metrics.lineRect.left() - hscroll,
		metrics.lineRect.top() - (lineAscent - fm.ascent()));
	metrics.lineHeight = line.isValid()
		? std::max(qreal(1.), line.height())
		: qreal(fmHeight);
	const auto fontPx = edit->font().pixelSize();
	metrics.fontSize = (fontPx > 0) ? qreal(fontPx) : qreal(fm.height() * 0.75);
}

[[nodiscard]] QVector<QTextLayout::FormatRange> BuildLineEditSelections(
		not_null<const QLineEdit*> edit) {
	auto selections = QVector<QTextLayout::FormatRange>();
	if (edit->hasSelectedText()) {
		const auto selStart = edit->selectionStart();
		const auto selLen = edit->selectedText().size();
		if (selStart >= 0 && selLen > 0) {
			auto range = QTextLayout::FormatRange();
			range.start = selStart;
			range.length = selLen;
			const auto cg = edit->hasFocus() ? QPalette::Active : QPalette::Inactive;
			range.format.setBackground(edit->palette().brush(cg, QPalette::Highlight));
			range.format.setForeground(edit->palette().brush(cg, QPalette::HighlightedText));
			selections.append(range);
		}
	}
	return selections;
}

void PaintLineEditGlyphs(
		QPainter &p,
		const LineEditLayoutMetrics &metrics,
		std::vector<AnimatingGlyph> &glyphs,
		const TextAnimationConfig &config,
		qreal dpr,
		crl::time now) {
	if (glyphs.empty()) {
		return;
	}
	const auto duration = crl::time(std::max(1, config.durationMs));
	const auto slideDist = config.slide
		? style::ConvertScaleExact(kSlideDistanceDip)
		: 0.;

	for (auto &g : glyphs) {
		if (g.rect.isEmpty()
			|| g.text.isEmpty()
			|| g.rect.right() <= metrics.contentRect.left()
			|| g.rect.left() >= metrics.contentRect.left() + metrics.contentRect.width()) {
			continue;
		}
		const auto t = Clamp01(float64(now - g.startTime) / float64(duration));
		const auto eased = ApplyEasing(config.easing, t);
		const auto clamped = Clamp01(eased);

		p.save();
		if (slideDist != 0.) {
			p.translate(0., -slideDist * (1. - eased));
		}
		if (config.scale || config.rotate) {
			const auto pivot = QPointF(g.rect.center().x(), g.baseline - g.fontSize / 3.);
			p.translate(pivot);
			if (config.scale) {
				const auto sc = std::max(0.01, eased);
				p.scale(sc, sc);
			}
			if (config.rotate) {
				p.rotate(kRotateDegrees * (1. - eased));
			}
			p.translate(-pivot);
		}

		if (config.blur && clamped < 1.) {
			const auto blurAlpha = 1. - clamped;
			if (blurAlpha > 0.015) {
				EnsureTextGlyphImage(g, dpr);
				if (!g.sharpImage.isNull()) {
					const auto &blurred = GetBlurredGlyphImage(g, clamped, dpr);
					p.setRenderHint(QPainter::SmoothPixmapTransform, true);
					p.setOpacity(blurAlpha);
					p.drawImage(
						QPointF(g.rect.left() - g.imagePad, g.rect.top() - g.imagePad),
						blurred);
				}
			}
		}

		const auto sharpAlpha = config.blur
			? ((clamped <= 0.2) ? 0. : (clamped - 0.2) / 0.8)
			: clamped;
		if (sharpAlpha > 0.004) {
			p.setRenderHint(QPainter::TextAntialiasing, true);
			p.setOpacity(sharpAlpha);
			p.setFont(g.font);
			p.setPen(g.color);
			p.drawText(QPointF(g.rect.left(), g.baseline), g.text);
		}
		p.restore();
	}
}

} // namespace

class GlyphOverlay final : public QWidget {
public:
	GlyphOverlay(
		not_null<QWidget*> host,
		not_null<QWidget*> watched,
		Fn<void(QPainter&, const QRect&)> paint,
		Fn<void()> onSourceHidden)
	: QWidget(host.get())
	, _watched(watched.get())
	, _paint(std::move(paint))
	, _onSourceHidden(std::move(onSourceHidden)) {
		setAttribute(Qt::WA_TransparentForMouseEvents);
		setAttribute(Qt::WA_NoSystemBackground);
		setFocusPolicy(Qt::NoFocus);
		setAutoFillBackground(false);
		hide();
		_watched->installEventFilter(this);
	}

	~GlyphOverlay() override {
		if (_watched) {
			_watched->removeEventFilter(this);
		}
	}

protected:
	void paintEvent(QPaintEvent *e) override {
		if (!_paint) {
			return;
		}
		auto p = QPainter(this);
		_paint(p, e->rect());
	}

	bool eventFilter(QObject *obj, QEvent *e) override {
		if (obj == _watched && e->type() == QEvent::Hide) {
			if (_onSourceHidden) {
				_onSourceHidden();
			}
		}
		return QWidget::eventFilter(obj, e);
	}

private:
	QPointer<QWidget> _watched;
	Fn<void(QPainter&, const QRect&)> _paint;
	Fn<void()> _onSourceHidden;
};

void SmoothCaret::reset() {
	_x = std::numeric_limits<qreal>::quiet_NaN();
	_y = 0.;
	_cellWidth = std::numeric_limits<qreal>::quiet_NaN();
	_targetHeight = 0.;
	_lastFrame = 0;
	_anchor = 0;
	_lastTargetKey = -1;
	_focused = false;
}

void SmoothCaret::wake(crl::time now) {
	_anchor = now;
}

void SmoothCaret::shiftBy(const QPointF &delta) {
	if (!std::isnan(_x)) {
		_x += delta.x();
		_y += delta.y();
	}
}

float64 SmoothCaret::blinkAlpha(crl::time now) {
	if (now < _anchor) {
		_anchor = now;
		return 1.;
	}
	const auto phase = (now - _anchor) % kBlinkPeriodMs;
	if (phase < kBlinkHoldMs) {
		return 1.;
	} else if (phase < kBlinkHoldMs + kBlinkFadeMs) {
		return 1. - SmoothStep(float64(phase - kBlinkHoldMs) / float64(kBlinkFadeMs));
	} else if (phase < kBlinkPeriodMs - kBlinkFadeMs) {
		return 0.;
	}
	return SmoothStep(
		float64(phase - (kBlinkPeriodMs - kBlinkFadeMs)) / float64(kBlinkFadeMs));
}

crl::time SmoothCaret::untilNextFade(crl::time now) const {
	const auto elapsed = std::max(crl::time(0), now - _anchor);
	const auto half = elapsed % (kBlinkPeriodMs / 2);
	if (half < kBlinkHoldMs) {
		return kBlinkHoldMs - half;
	}
	return 0;
}

crl::time SmoothCaret::draw(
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
		crl::time now) {
	if (!active || targetRect.height() <= 0.) {
		if (_focused) {
			reset();
		}
		return -1;
	}

	if (!_focused) {
		_focused = true;
		_anchor = now;
	}

	const auto targetX = targetRect.left();
	const auto targetY = targetRect.center().y();
	const auto lineHeight = std::max(qreal(1.), targetRect.height());

	const auto dtMs = (_lastFrame == 0)
		? 16.
		: std::clamp(float64(now - _lastFrame), 1., 50.);
	_lastFrame = now;

	const auto pace = std::clamp(float64(config.cursorPace) / 100., 0.05, 0.95);
	const auto step = 1. - std::pow(1. - pace, dtMs / 16.);

	const auto targetKey = int(std::lround(targetX * 4.)) * 10007
		+ int(std::lround(targetY * 4.));
	if (_lastTargetKey != targetKey) {
		_lastTargetKey = targetKey;
		_anchor = now;
	}

	if (std::isnan(_x)) {
		_x = targetX;
		_y = targetY;
		_targetHeight = lineHeight;
	} else {
		_x += (targetX - _x) * step;
		_y += (targetY - _y) * step;
		_targetHeight += (lineHeight - _targetHeight) * step;
	}

	const auto shape = static_cast<CaretShape>(config.cursorShape);
	const auto isCellShape = (shape == CaretShape::Block)
		|| (shape == CaretShape::Underline);
	if (isCellShape) {
		if (std::isnan(_cellWidth)) {
			_cellWidth = cellWidth;
		} else {
			_cellWidth += (cellWidth - _cellWidth) * step;
		}
	} else {
		_cellWidth = cellWidth;
	}

	const auto dx = std::abs(targetX - _x);
	const auto dy = std::abs(targetY - _y);
	const auto dCell = isCellShape ? std::abs(cellWidth - _cellWidth) : 0.;
	const auto moving = (dx > 0.35) || (dy > 0.35) || (dCell > 0.35);
	if (!moving) {
		_x = targetX;
		_y = targetY;
		_targetHeight = lineHeight;
		if (isCellShape) {
			_cellWidth = cellWidth;
		}
	}

	const auto shouldBlink = config.cursorBlink && windowActive;
	const auto alpha = (shouldBlink && !moving)
		? blinkAlpha(now)
		: (_anchor = now, 1.);

	const auto scaleFactor = style::Scale() / 100.;
	auto rect = QRectF();
	auto radius = qreal(0.);
	auto shapeAlpha = 1.;

	const auto currentTop = _y - _targetHeight * 0.5;
	const auto currentBottom = _y + _targetHeight * 0.5;

	if (shape == CaretShape::Underline) {
		const auto h = std::max(1.8, 2.0 * scaleFactor);
		const auto w = std::max(qreal(4.), _cellWidth);
		const auto left = isRtl ? (_x - w) : _x;
		const auto bottom = currentBottom - _targetHeight * 0.06;
		rect = QRectF(left, bottom - h, w, h);
		radius = h * 0.5;
	} else if (shape == CaretShape::Block) {
		const auto inset = _targetHeight * 0.06;
		const auto w = std::max(qreal(4.), _cellWidth);
		const auto left = isRtl ? (_x - w) : _x;
		rect = QRectF(left, currentTop + inset, w, std::max(qreal(2.), _targetHeight - inset * 2.));
		radius = std::min(rect.width(), rect.height()) * 0.18;
		shapeAlpha = kBlockCaretAlpha;
	} else {
		const auto w = (shape == CaretShape::Thin)
			? std::max(1.0, 1.2 * scaleFactor)
			: (shape == CaretShape::Bold)
			? std::max(2.5, 3.5 * scaleFactor)
			: std::max(1.5, 2.0 * scaleFactor);
		const auto inset = _targetHeight * 0.06;
		auto left = _x - w * 0.5;
		if (clipMaxX > clipMinX) {
			left = std::clamp(left, clipMinX, std::max(clipMinX, clipMaxX - w));
		}
		rect = QRectF(left, currentTop + inset, w, std::max(qreal(2.), _targetHeight - inset * 2.));
		radius = w * 0.5;
	}

	auto color = (config.cursorColor == int(CaretColorMode::Accent))
		? accentColor
		: themeColor;
	if (config.cursorColor == int(CaretColorMode::Rainbow)) {
		color = RainbowColor(color, now);
	}

	const auto finalAlpha = alpha * shapeAlpha;
	if (finalAlpha > 0.004) {
		p.save();
		auto hq = PainterHighQualityEnabler(p);
		auto fillColor = color;
		fillColor.setAlphaF(std::clamp(fillColor.alphaF() * finalAlpha, 0., 1.));
		p.setPen(Qt::NoPen);
		p.setBrush(fillColor);
		p.drawRoundedRect(rect, radius, radius);
		p.restore();
	}

	if (moving) {
		return 0;
	}
	auto delay = shouldBlink ? untilNextFade(now) : crl::time(-1);
	if (config.cursorColor == int(CaretColorMode::Rainbow)) {
		delay = (delay < 0) ? kRainbowStepMs : std::min(delay, kRainbowStepMs);
	}
	return delay;
}

TextEditAnimator::TextEditAnimator(not_null<QTextEdit*> edit)
: _edit(edit)
, _lastPlainText(edit->document()->toPlainText())
, _lastScroll(
	edit->horizontalScrollBar()->value(),
	edit->verticalScrollBar()->value())
, _animation([this](crl::time) {
	stepAnimation();
	return _animation.animating();
})
, _wakeTimer([this] {
	if (_edit->isVisible()) {
		repaintViewport();
	}
})
, _overlayHideTimer([this] {
	if (_glyphs.empty()) {
		hideOverlay();
	}
}) {
	TextAnimationConfigChanges(
	) | rpl::on_next([this] {
		const auto &config = GetTextAnimationConfig();
		if (!config.enabled) {
			_glyphs.clear();
			_caret.reset();
			_animation.stop();
			_wakeTimer.cancel();
			hideOverlay();
		} else {
			if (!config.cursorEnabled) {
				_caret.reset();
			}
			for (auto &g : _glyphs) {
				g.sharpImage = QImage();
				g.blurredImage = QImage();
				g.cachedBlurKey = -1;
			}
			if (!_glyphs.empty()) {
				syncOverlay(true);
			}
		}
		repaintViewport();
	}, _lifetime);
}

TextEditAnimator::~TextEditAnimator() {
	_animation.stop();
	_wakeTimer.cancel();
	_overlayHideTimer.cancel();
	if (_overlay) {
		delete _overlay;
	}
}

bool TextEditAnimator::isPreview() const {
	if (_edit->property(kPreviewPropertyName).toBool()) {
		return true;
	}
	if (const auto parent = _edit->parentWidget()) {
		return parent->property(kPreviewPropertyName).toBool();
	}
	return false;
}

QRect TextEditAnimator::computeOverlayDirtyRect(
		const TextAnimationConfig &config,
		crl::time now) const {
	if (!_overlay || !_overlay->parentWidget()) {
		return QRect();
	}
	const auto vp = _edit->viewport();
	if (!vp || _glyphs.empty()) {
		return QRect();
	}
	const auto origin = vp->mapTo(_overlay->parentWidget(), QPoint(0, 0))
		- _overlay->pos();
	const auto dirty = ComputeGlyphsDirtyRect(_glyphs, origin, config, now);
	return dirty.isEmpty() ? _overlay->rect() : dirty;
}

void TextEditAnimator::invalidateOverlay(const QRect &currDirty) {
	if (!_overlay || !_overlay->isVisible()) {
		_lastOverlayDirtyRect = QRect();
		return;
	}
	const auto updateRect = _lastOverlayDirtyRect
		.united(currDirty)
		.intersected(_overlay->rect());
	_lastOverlayDirtyRect = currDirty.intersected(_overlay->rect());
	if (!updateRect.isEmpty()) {
		_overlay->update(updateRect);
	}
}

void TextEditAnimator::repaintViewport() {
	const auto &config = GetTextAnimationConfig();
	if (!_glyphs.empty()) {
		syncOverlay();
	}
	if (const auto vp = _edit->viewport()) {
		vp->update();
	}
	if (_overlay && _overlay->isVisible()) {
		const auto now = _lastPaintNow ? _lastPaintNow : crl::now();
		invalidateOverlay(computeOverlayDirtyRect(config, now));
	}
}

void TextEditAnimator::stepAnimation() {
	if (!_edit->isVisible()) {
		_animation.stop();
		hideOverlay();
		return;
	}
	const auto &config = GetTextAnimationConfig();
	const auto now = crl::now();
	const auto xOffset = _edit->horizontalScrollBar()->value();
	const auto yOffset = _edit->verticalScrollBar()->value();
	const auto shift = QPointF(-xOffset, -yOffset);
	_lastScroll = QPoint(xOffset, yOffset);

	const auto prevCount = _glyphs.size();
	measureGlyphs(shift, config, now);
	const auto expired = (_glyphs.size() != prevCount);
	_lastPaintNow = now;

	if (!_glyphs.empty()) {
		syncOverlay();
	}
	const auto useOverlay = (_overlay && _overlay->isVisible());
	const auto caretDue = (_lastCaretDelay == 0)
		|| (_lastCaretDelay > 0 && now >= _nextCaretPaintTime);

	if (expired || !useOverlay || caretDue) {
		if (const auto vp = _edit->viewport()) {
			vp->update();
		}
	}
	if (useOverlay) {
		const auto currDirty = _glyphs.empty()
			? QRect()
			: computeOverlayDirtyRect(config, now);
		invalidateOverlay(currDirty);
		if (_glyphs.empty()) {
			scheduleHideOverlay();
		}
	}
	if (_glyphs.empty() && !caretDue) {
		const auto remaining = (_lastCaretDelay > 0 && _nextCaretPaintTime > now)
			? (_nextCaretPaintTime - now)
			: _lastCaretDelay;
		syncTimers(remaining);
	}
}

void TextEditAnimator::hideOverlay() {
	_overlayHideTimer.cancel();
	_lastOverlayDirtyRect = QRect();
	_lastVpSize = QSize();
	if (_overlay) {
		_overlay->hide();
	}
}

void TextEditAnimator::scheduleHideOverlay() {
	if (_overlay && _overlay->isVisible() && !_overlayHideTimer.isActive()) {
		_overlayHideTimer.callOnce(0);
	}
}

void TextEditAnimator::syncOverlay(bool force) {
	const auto &config = GetTextAnimationConfig();
	const auto vp = _edit->viewport();
	if (_glyphs.empty()
		|| !config.enabled
		|| !_edit->isVisible()
		|| !vp
		|| vp->width() <= 0
		|| vp->height() <= 0) {
		hideOverlay();
		return;
	}
	if (!force
		&& _overlay
		&& _overlay->isVisible()
		&& _overlay->parentWidget()) {
		const auto host = _overlay->parentWidget();
		const auto vpTopLeft = vp->mapTo(host, QPoint(0, 0));
		if (vpTopLeft == _lastVpPosInHost && vp->size() == _lastVpSize) {
			return;
		}
	}
	const auto overflow = ComputeOverflowMargins(config);
	const auto initialDeficit = ComputeOverflowDeficit(
		vp->rect(),
		vp->size(),
		overflow);
	const auto found = FindOverlayHost(
		vp,
		vp->rect(),
		_edit,
		overflow,
		initialDeficit);
	if (!found.host || !found.branch) {
		hideOverlay();
		return;
	}
	if (_overlay && _overlay->parentWidget() != found.host) {
		delete _overlay;
	}
	if (!_overlay) {
		_overlay = new GlyphOverlay(
			found.host,
			_edit,
			[this](QPainter &p, const QRect &clip) {
				paintOverlay(p, clip);
			},
			[this] {
				_glyphs.clear();
				_lastOverlayDirtyRect = QRect();
				_lastVpSize = QSize();
				_overlayHideTimer.cancel();
				if (_overlay) {
					_overlay->hide();
				}
			});
	}
	_overlayHideTimer.cancel();
	const auto vpTopLeft = vp->mapTo(found.host, QPoint(0, 0));
	const auto vpRectInHost = QRect(vpTopLeft, vp->size());
	const auto desiredRect = vpRectInHost
		.adjusted(-overflow.left, -overflow.top, overflow.right, overflow.bottom)
		.intersected(found.host->rect());
	if (desiredRect.isEmpty()) {
		_overlay->hide();
		_lastOverlayDirtyRect = QRect();
		_lastVpSize = QSize();
		return;
	}
	_lastVpPosInHost = vpTopLeft;
	_lastVpSize = vp->size();
	if (_overlay->geometry() != desiredRect) {
		_overlay->setGeometry(desiredRect);
		_lastOverlayDirtyRect = _overlay->rect();
	}
	StackOverlayAbove(_overlay, found.host, found.branch);
	if (!_overlay->isVisible()) {
		_overlay->show();
		_lastOverlayDirtyRect = QRect();
	}
}

void TextEditAnimator::syncTimers(crl::time nextDelay) {
	if (nextDelay == 0) {
		_wakeTimer.cancel();
		if (!_animation.animating()) {
			_animation.start();
		}
	} else if (nextDelay > 0) {
		_animation.stop();
		if (!_wakeTimer.isActive() || _wakeTimer.remainingTime() > nextDelay) {
			_wakeTimer.callOnce(nextDelay);
		}
	} else {
		_animation.stop();
		_wakeTimer.cancel();
	}
}

void TextEditAnimator::clearGlyphs() {
	_glyphs.clear();
	_lastPlainText = _edit->document()->toPlainText();
	hideOverlay();
}

void TextEditAnimator::onPaletteChanged() {
	for (auto &glyph : _glyphs) {
		glyph.sharpImage = QImage();
		glyph.blurredImage = QImage();
		glyph.cachedBlurKey = -1;
	}
	repaintViewport();
}

void TextEditAnimator::onScrollChanged() {
	const auto nowScroll = QPoint(
		_edit->horizontalScrollBar()->value(),
		_edit->verticalScrollBar()->value());
	const auto delta = _lastScroll - nowScroll;
	_lastScroll = nowScroll;
	if (!delta.isNull()) {
		_caret.shiftBy(QPointF(delta));
		if (!_glyphs.empty()) {
			const auto now = crl::now();
			measureGlyphs(QPointF(-nowScroll.x(), -nowScroll.y()), GetTextAnimationConfig(), now);
			_lastPaintNow = now;
			if (_overlay && _overlay->isVisible()) {
				_lastOverlayDirtyRect = _overlay->rect();
			}
			repaintViewport();
		}
	}
}

void TextEditAnimator::onFocusChanged(bool focused) {
	if (!focused && !isPreview()) {
		_caret.reset();
		if (_glyphs.empty()) {
			syncTimers(-1);
		}
	} else {
		_caret.wake(crl::now());
	}
	repaintViewport();
}

void TextEditAnimator::onCursorMoved() {
	_caret.wake(crl::now());
	if (GetTextAnimationConfig().enabled && GetTextAnimationConfig().cursorEnabled) {
		repaintViewport();
	}
}

void TextEditAnimator::shiftGlyphs(int pos, int removed, int added) {
	const auto oldEnd = pos + removed;
	const auto delta = added - removed;
	for (auto i = int(_glyphs.size()) - 1; i >= 0; --i) {
		auto &g = _glyphs[i];
		if (g.end <= pos) {
			continue;
		}
		if (g.start >= oldEnd) {
			g.start += delta;
			g.end += delta;
		} else {
			_glyphs.erase(_glyphs.begin() + i);
		}
	}
}

void TextEditAnimator::spawnGlyphs(
		const QString &text,
		int from,
		int till,
		crl::time now) {
	const auto length = text.size();
	if (from >= till || length <= 0) {
		return;
	}
	auto finder = QTextBoundaryFinder(QTextBoundaryFinder::Grapheme, text);
	const auto start = SnapGraphemeFloor(finder, from, length);
	const auto end = SnapGraphemeCeil(finder, till, length);
	if (end - start > kMaxAnimatedPasteLength) {
		return;
	}
	auto pos = start;
	while (pos < end && int(_glyphs.size()) < kMaxAnimatingGlyphs) {
		finder.setPosition(pos);
		auto next = finder.toNextBoundary();
		if (next <= pos || next > end) {
			next = std::min(pos + 1, end);
		}
		if (!IsBlankCluster(text, pos, next)) {
			const auto isEmoji = (next - pos == 1)
				&& (text.at(pos) == QChar::ObjectReplacementCharacter);
			_glyphs.push_back(AnimatingGlyph{
				.start = pos,
				.end = next,
				.startTime = now,
				.isEmoji = isEmoji,
			});
		}
		pos = next;
	}
}

void TextEditAnimator::onDocumentChanged(bool suppressAnimation) {
	const auto newText = _edit->document()->toPlainText();
	const auto &config = GetTextAnimationConfig();
	if (!config.enabled || suppressAnimation || (!_edit->isVisible() && !isPreview())) {
		_lastPlainText = newText;
		if (suppressAnimation || !config.enabled) {
			_glyphs.clear();
			hideOverlay();
		}
		return;
	}
	if (newText == _lastPlainText) {
		return;
	}
	const auto diff = ComputeTextDiff(_lastPlainText, newText);
	_lastPlainText = newText;

	shiftGlyphs(diff.pos, diff.removed, diff.added);

	const auto now = crl::now();
	if (diff.added > 0 && diff.added <= kMaxAnimatedPasteLength) {
		spawnGlyphs(newText, diff.pos, diff.pos + diff.added, now);
	}
	_caret.wake(now);
	if (!_glyphs.empty()) {
		const auto shift = QPointF(
			-_edit->horizontalScrollBar()->value(),
			-_edit->verticalScrollBar()->value());
		measureGlyphs(shift, config, now);
		_lastPaintNow = now;
		repaintViewport();
	} else if (config.cursorEnabled) {
		repaintViewport();
	}
}

void TextEditAnimator::measureGlyphs(
		const QPointF &shift,
		const TextAnimationConfig &config,
		crl::time now) {
	if (_glyphs.empty()) {
		return;
	}
	const auto doc = _edit->document();
	const auto docLayout = doc->documentLayout();
	const auto totalChars = doc->characterCount();
	const auto duration = crl::time(std::max(1, config.durationMs));
	const auto defaultFont = _edit->font();
	const auto defaultColor = _edit->palette().color(QPalette::Text);
	const auto selCursor = _edit->textCursor();
	const auto hasSel = selCursor.hasSelection();
	const auto selStart = hasSel ? selCursor.selectionStart() : -1;
	const auto selEnd = hasSel ? selCursor.selectionEnd() : -1;
	const auto selCg = (_edit->hasFocus() || isPreview())
		? QPalette::Active
		: QPalette::Inactive;
	const auto selColor = hasSel
		? _edit->palette().color(selCg, QPalette::HighlightedText)
		: QColor();

	for (auto i = int(_glyphs.size()) - 1; i >= 0; --i) {
		auto &g = _glyphs[i];
		if (now - g.startTime >= duration
			|| g.start < 0
			|| g.end >= totalChars
			|| g.start >= g.end) {
			_glyphs.erase(_glyphs.begin() + i);
			continue;
		}
		const auto block = doc->findBlock(g.start);
		const auto layout = block.isValid() ? block.layout() : nullptr;
		if (!layout || layout->lineCount() <= 0) {
			_glyphs.erase(_glyphs.begin() + i);
			continue;
		}
		const auto startInBlock = g.start - block.position();
		const auto endInBlock = g.end - block.position();
		const auto line = layout->lineForTextPosition(startInBlock);
		if (!line.isValid()) {
			_glyphs.erase(_glyphs.begin() + i);
			continue;
		}
		const auto blockRect = docLayout->blockBoundingRect(block);
		const auto origin = blockRect.topLeft() + shift;
		const auto clusterText = block.text().mid(startInBlock, endInBlock - startInBlock);
		auto cursor = QTextCursor(doc);
		cursor.setPosition(std::min(g.end, totalChars - 1));
		const auto charFmt = cursor.charFormat();
		const auto font = charFmt.font().resolve(defaultFont);
		const auto fgBrush = charFmt.foreground();
		auto color = (fgBrush.style() != Qt::NoBrush)
			? fgBrush.color()
			: defaultColor;
		if (hasSel && g.start >= selStart && g.end <= selEnd) {
			color = selColor;
		}

		const auto x0 = line.cursorToX(startInBlock);
		const auto lineEnd = line.textStart() + line.textLength();
		auto x1 = (endInBlock <= lineEnd)
			? line.cursorToX(endInBlock)
			: x0;
		if (std::abs(x1 - x0) < 0.1) {
			const auto fm = QFontMetricsF(font);
			const auto advance = fm.horizontalAdvance(clusterText);
			x1 = x0 + std::max(advance, qreal(1.));
		}
		const auto left = origin.x() + std::min(x0, x1);
		const auto right = origin.x() + std::max(x0, x1);
		const auto top = origin.y() + line.y();
		const auto bottom = top + line.height();
		const auto newRect = QRectF(
			left,
			top,
			std::max(qreal(1.), right - left),
			std::max(qreal(1.), bottom - top));
		if (std::abs(newRect.width() - g.rect.width()) > 0.5
			|| std::abs(newRect.height() - g.rect.height()) > 0.5
			|| clusterText != g.text
			|| font != g.font
			|| color != g.color) {
			g.sharpImage = QImage();
			g.blurredImage = QImage();
			g.cachedBlurKey = -1;
		}
		g.text = clusterText;
		g.font = font;
		g.color = color;
		g.rect = newRect;
		g.baseline = top + line.ascent();
		const auto px = font.pixelSize();
		g.fontSize = (px > 0) ? qreal(px) : qreal(QFontMetricsF(font).height() * 0.75);
	}
}

void TextEditAnimator::ensureGlyphImage(AnimatingGlyph &glyph, qreal dpr) {
	EnsureTextGlyphImage(glyph, dpr);
}

void TextEditAnimator::paintGlyphs(
		QPainter &p,
		const QPointF &shift,
		const QSize &vpSize,
		qreal dpr,
		const TextAnimationConfig &config,
		crl::time now) {
	if (_glyphs.empty()) {
		return;
	}
	const auto xOffset = -shift.x();
	const auto yOffset = -shift.y();
	const auto duration = float64(std::max(1, config.durationMs));
	const auto slideDist = config.slide
		? style::ConvertScaleExact(kSlideDistanceDip)
		: 0.;

	auto hasEmoji = false;
	for (const auto &g : _glyphs) {
		if (g.isEmoji) {
			hasEmoji = true;
			break;
		}
	}
	auto docLayout = hasEmoji ? _edit->document()->documentLayout() : nullptr;
	QAbstractTextDocumentLayout::PaintContext emojiCtx;
	if (hasEmoji) {
		for (const auto &extra : _edit->extraSelections()) {
			emojiCtx.selections.append({ extra.cursor, extra.format });
		}
		emojiCtx.palette = _edit->palette();
		emojiCtx.cursorPosition = -1;
	}

	for (auto &g : _glyphs) {
		if (g.rect.isEmpty()
			|| g.rect.bottom() <= 0.
			|| g.rect.top() >= vpSize.height()
			|| g.rect.right() <= 0.
			|| g.rect.left() >= vpSize.width()) {
			continue;
		}
		const auto t = Clamp01(float64(now - g.startTime) / duration);
		p.save();

		if (g.isEmoji && docLayout) {
			const auto pop = std::max(0.01, ApplyPop(config.easing, t));
			const auto alpha = Clamp01(t * 3.);
			const auto center = g.rect.center();
			p.translate(center);
			p.scale(pop, pop);
			if (config.rotate) {
				p.rotate(kRotateDegrees * (1. - t));
			}
			p.translate(-center);
			p.setOpacity(alpha);
			p.setClipRect(g.rect, Qt::IntersectClip);
			p.translate(-xOffset, -yOffset);
			auto glyphCtx = emojiCtx;
			glyphCtx.clip = g.rect.translated(xOffset, yOffset);
			docLayout->draw(&p, glyphCtx);
			p.restore();
			continue;
		}

		const auto eased = ApplyEasing(config.easing, t);
		const auto clamped = Clamp01(eased);
		if (slideDist != 0.) {
			p.translate(0., -slideDist * (1. - eased));
		}
		if (config.scale || config.rotate) {
			const auto pivot = QPointF(g.rect.center().x(), g.baseline - g.fontSize / 3.);
			p.translate(pivot);
			if (config.scale) {
				const auto sc = std::max(0.01, eased);
				p.scale(sc, sc);
			}
			if (config.rotate) {
				p.rotate(kRotateDegrees * (1. - eased));
			}
			p.translate(-pivot);
		}

		if (config.blur && clamped < 1.) {
			const auto blurAlpha = 1. - clamped;
			if (blurAlpha > 0.015) {
				ensureGlyphImage(g, dpr);
				if (!g.sharpImage.isNull()) {
					const auto &blurred = GetBlurredGlyphImage(g, clamped, dpr);
					p.setRenderHint(QPainter::SmoothPixmapTransform, true);
					p.setOpacity(blurAlpha);
					p.drawImage(
						QPointF(g.rect.left() - g.imagePad, g.rect.top() - g.imagePad),
						blurred);
				}
			}
		}

		const auto sharpAlpha = config.blur
			? ((clamped <= 0.2) ? 0. : (clamped - 0.2) / 0.8)
			: clamped;
		if (sharpAlpha > 0.004 && !g.text.isEmpty()) {
			p.setRenderHint(QPainter::TextAntialiasing, true);
			p.setOpacity(sharpAlpha);
			p.setFont(g.font);
			p.setPen(g.color);
			p.drawText(QPointF(g.rect.left(), g.baseline), g.text);
		}

		p.restore();
	}
}

void TextEditAnimator::paintOverlay(QPainter &p, const QRect &clipRect) {
	const auto &config = GetTextAnimationConfig();
	const auto vp = _edit->viewport();
	if (!config.enabled
		|| _edit->isReadOnly()
		|| !_edit->isVisible()
		|| _glyphs.empty()
		|| !vp
		|| !_overlay
		|| !_overlay->parentWidget()) {
		return;
	}
	const auto host = _overlay->parentWidget();
	const auto vpOriginInOverlay = vp->mapTo(host, QPoint(0, 0)) - _overlay->pos();
	const auto vpRectInOverlay = QRect(vpOriginInOverlay, vp->size());

	const auto overflow = ComputeOverflowMargins(config);
	const auto hBar = _edit->horizontalScrollBar();
	const auto vBar = _edit->verticalScrollBar();
	const auto xOffset = hBar->value();
	const auto yOffset = vBar->value();
	const auto allowLeft = (xOffset <= hBar->minimum());
	const auto allowRight = (xOffset >= hBar->maximum());
	const auto allowTop = (yOffset <= vBar->minimum());
	const auto allowBottom = (yOffset >= vBar->maximum());

	const auto glyphClip = vpRectInOverlay.adjusted(
		allowLeft ? -overflow.left : 0,
		allowTop ? -overflow.top : 0,
		allowRight ? overflow.right : 0,
		allowBottom ? overflow.bottom : 0);

	const auto clip = clipRect.intersected(glyphClip);
	if (clip.isEmpty()) {
		return;
	}
	p.setClipRect(clip);
	p.translate(vpOriginInOverlay);

	const auto now = _lastPaintNow ? _lastPaintNow : crl::now();
	const auto shift = QPointF(-xOffset, -yOffset);
	paintGlyphs(p, shift, vp->size(), _overlay->devicePixelRatioF(), config, now);
}

bool TextEditAnimator::handlePaint(QPaintEvent *e, bool hasPreedit) {
	const auto &config = GetTextAnimationConfig();
	if (!config.enabled || hasPreedit || _edit->isReadOnly()) {
		if (!config.enabled) {
			syncTimers(-1);
		}
		if (!_glyphs.empty()) {
			_glyphs.clear();
		}
		scheduleHideOverlay();
		return false;
	}

	const auto now = crl::now();
	const auto xOffset = _edit->horizontalScrollBar()->value();
	const auto yOffset = _edit->verticalScrollBar()->value();
	const auto shift = QPointF(-xOffset, -yOffset);
	_lastScroll = QPoint(xOffset, yOffset);

	measureGlyphs(shift, config, now);
	_lastPaintNow = now;

	const auto preview = isPreview();
	const auto cursorActive = config.cursorEnabled
		&& (_edit->hasFocus() || preview)
		&& _edit->isEnabled()
		&& !_edit->textCursor().hasSelection();

	if (!config.cursorEnabled && _glyphs.empty()) {
		syncTimers(-1);
		scheduleHideOverlay();
		return false;
	}

	const auto vp = _edit->viewport();
	const auto dpr = vp->devicePixelRatioF();
	const auto clipRect = e->rect();
	const auto doc = _edit->document();
	const auto docLayout = doc->documentLayout();

	auto p = QPainter(vp);
	p.setClipRect(clipRect);

	QAbstractTextDocumentLayout::PaintContext ctx;
	for (const auto &extra : _edit->extraSelections()) {
		ctx.selections.append({ extra.cursor, extra.format });
	}
	ctx.palette = _edit->palette();
	if (!config.cursorEnabled
		&& _edit->hasFocus()
		&& _edit->isEnabled()
		&& !_edit->textCursor().hasSelection()) {
		ctx.cursorPosition = _edit->textCursor().position();
	} else {
		ctx.cursorPosition = -1;
	}

	const auto cursor = _edit->textCursor();
	if (cursor.hasSelection()) {
		QAbstractTextDocumentLayout::Selection sel;
		sel.cursor = cursor;
		const auto cg = (_edit->hasFocus() || preview)
			? QPalette::Active
			: QPalette::Inactive;
		sel.format.setBackground(ctx.palette.brush(cg, QPalette::Highlight));
		sel.format.setForeground(ctx.palette.brush(cg, QPalette::HighlightedText));
		ctx.selections.append(sel);
	}

	ctx.clip = QRectF(clipRect).translated(xOffset, yOffset);

	struct MaskedLine {
		QTextBlock block;
		int lineIndex = 0;
		QRect bandRect;
	};
	auto maskedLines = std::vector<MaskedLine>();
	auto fallbackExclude = std::vector<QRectF>();
	const auto hiddenRanges = !_glyphs.empty()
		? CollectHiddenTextRanges(_glyphs)
		: std::vector<CharRange>();

	if (!_glyphs.empty()) {
		for (const auto &g : _glyphs) {
			if (g.isEmoji) {
				fallbackExclude.push_back(g.rect);
				continue;
			}
			const auto block = doc->findBlock(g.start);
			const auto layout = block.isValid() ? block.layout() : nullptr;
			if (!layout || layout->lineCount() <= 0) {
				fallbackExclude.push_back(g.rect);
				continue;
			}
			const auto startInBlock = g.start - block.position();
			const auto line = layout->lineForTextPosition(startInBlock);
			if (!line.isValid()) {
				fallbackExclude.push_back(g.rect);
				continue;
			}
			const auto lineText = block.text().mid(line.textStart(), line.textLength());
			if (lineText.contains(QChar::ObjectReplacementCharacter)) {
				fallbackExclude.push_back(g.rect);
				continue;
			}
			const auto blockNum = block.blockNumber();
			const auto lineIdx = line.lineNumber();
			auto exists = false;
			for (const auto &ml : maskedLines) {
				if (ml.block.blockNumber() == blockNum && ml.lineIndex == lineIdx) {
					exists = true;
					break;
				}
			}
			if (!exists) {
				const auto blockRect = docLayout->blockBoundingRect(block);
				const auto topF = blockRect.top() + shift.y() + line.y();
				const auto topI = int(std::floor(topF));
				const auto bottomI = int(std::ceil(topF + line.height()));
				maskedLines.push_back({
					.block = block,
					.lineIndex = lineIdx,
					.bandRect = QRect(0, topI, vp->width(), std::max(1, bottomI - topI)),
				});
			}
		}
	}

	p.save();
	if (!maskedLines.empty()) {
		auto region = QRegion(clipRect);
		for (const auto &ml : maskedLines) {
			region -= ml.bandRect;
		}
		p.setClipRegion(region, Qt::IntersectClip);
	}
	if (!fallbackExclude.empty()) {
		auto exclude = QPainterPath();
		exclude.setFillRule(Qt::WindingFill);
		for (const auto &r : fallbackExclude) {
			exclude.addRect(r);
		}
		auto keep = QPainterPath();
		keep.addRect(QRectF(clipRect));
		keep = keep.subtracted(exclude.simplified());
		p.setClipPath(keep, Qt::IntersectClip);
	}
	p.translate(-xOffset, -yOffset);
	docLayout->draw(&p, ctx);
	p.restore();

	if (!maskedLines.empty()) {
		const auto defaultFont = _edit->font();
		const auto defaultPenColor = ctx.palette.color(QPalette::Text);
		for (const auto &ml : maskedLines) {
			const auto blockLayout = ml.block.layout();
			if (!blockLayout || ml.lineIndex >= blockLayout->lineCount()) {
				continue;
			}
			const auto line = blockLayout->lineAt(ml.lineIndex);
			if (!line.isValid()) {
				continue;
			}
			const auto blockPos = ml.block.position();
			const auto lineStart = line.textStart();
			const auto lineLen = line.textLength();
			const auto lineEnd = lineStart + lineLen;
			const auto lineText = ml.block.text().mid(lineStart, lineLen);

			auto formats = QVector<QTextLayout::FormatRange>();
			for (auto it = ml.block.begin(); !it.atEnd(); ++it) {
				const auto frag = it.fragment();
				if (!frag.isValid()) {
					continue;
				}
				const auto fStart = frag.position() - blockPos;
				const auto fEnd = fStart + frag.length();
				const auto ovStart = std::max(fStart, lineStart);
				const auto ovEnd = std::min(fEnd, lineEnd);
				if (ovStart < ovEnd) {
					auto range = QTextLayout::FormatRange();
					range.start = ovStart - lineStart;
					range.length = ovEnd - ovStart;
					range.format = frag.charFormat();
					formats.append(range);
				}
			}
			for (const auto &extra : blockLayout->formats()) {
				const auto ovStart = std::max(extra.start, lineStart);
				const auto ovEnd = std::min(extra.start + extra.length, lineEnd);
				if (ovStart < ovEnd) {
					auto range = QTextLayout::FormatRange();
					range.start = ovStart - lineStart;
					range.length = ovEnd - ovStart;
					range.format = extra.format;
					formats.append(range);
				}
			}
			for (const auto &sel : ctx.selections) {
				const auto sStart = sel.cursor.selectionStart() - blockPos;
				const auto sEnd = sel.cursor.selectionEnd() - blockPos;
				const auto ovStart = std::max(sStart, lineStart);
				const auto ovEnd = std::min(sEnd, lineEnd);
				if (ovStart < ovEnd) {
					auto range = QTextLayout::FormatRange();
					range.start = ovStart - lineStart;
					range.length = ovEnd - ovStart;
					range.format = sel.format;
					formats.append(range);
				}
			}
			for (const auto &hr : hiddenRanges) {
				const auto hStart = hr.start - blockPos;
				const auto hEnd = hr.end - blockPos;
				const auto ovStart = std::max(hStart, lineStart);
				const auto ovEnd = std::min(hEnd, lineEnd);
				if (ovStart < ovEnd) {
					auto range = QTextLayout::FormatRange();
					range.start = ovStart - lineStart;
					range.length = ovEnd - ovStart;
					range.format.setForeground(QBrush(Qt::transparent));
					range.format.setUnderlineColor(Qt::transparent);
					formats.append(range);
				}
			}

			auto localLayout = QTextLayout(lineText, blockLayout->font().resolve(defaultFont));
			auto opt = blockLayout->textOption();
			opt.setWrapMode(QTextOption::NoWrap);
			localLayout.setTextOption(opt);
			localLayout.setFormats(formats);
			localLayout.beginLayout();
			auto localLine = localLayout.createLine();
			if (localLine.isValid()) {
				localLine.setLineWidth(line.width());
				localLine.setPosition(QPointF(0., 0.));
			}
			localLayout.endLayout();

			const auto blockRect = docLayout->blockBoundingRect(ml.block);
			const auto origin = blockRect.topLeft() + shift;
			const auto dx = localLine.isValid() ? (line.x() - localLine.x()) : line.x();
			const auto dy = localLine.isValid() ? (line.ascent() - localLine.ascent()) : 0.;

			p.save();
			p.setClipRect(clipRect.intersected(ml.bandRect), Qt::IntersectClip);
			p.setPen(defaultPenColor);
			localLayout.draw(&p, QPointF(origin.x() + dx, origin.y() + line.y() + dy));
			p.restore();
		}
	}

	const auto useOverlay = (_overlay && _overlay->isVisible());
	auto anyGlyphs = false;
	if (!_glyphs.empty()) {
		anyGlyphs = true;
		if (!useOverlay) {
			paintGlyphs(p, shift, vp->size(), dpr, config, now);
		}
	} else if (useOverlay) {
		scheduleHideOverlay();
	}

	auto caretDelay = crl::time(-1);
	if (config.cursorEnabled) {
		auto targetRect = QRectF();
		auto cellWidth = qreal(8.);
		auto isRtl = false;

		if (cursorActive) {
			const auto pos = cursor.position();
			const auto block = doc->findBlock(pos);
			const auto layout = block.isValid() ? block.layout() : nullptr;
			const auto posInBlock = pos - block.position();
			const auto line = (layout && layout->lineCount() > 0)
				? layout->lineForTextPosition(posInBlock)
				: QTextLine();
			if (line.isValid()) {
				const auto blockRect = docLayout->blockBoundingRect(block);
				const auto origin = blockRect.topLeft() + shift;
				const auto cx = origin.x() + line.cursorToX(posInBlock);
				const auto top = origin.y() + line.y();
				targetRect = QRectF(cx, top, 1., std::max(qreal(1.), line.height()));

				const auto blockText = block.text();
				const auto fm = QFontMetricsF(_edit->font());
				const auto fallbackW = std::max(qreal(6.), fm.horizontalAdvance(u'o'));
				cellWidth = fallbackW;
				if (posInBlock < blockText.size()) {
					auto finder = QTextBoundaryFinder(QTextBoundaryFinder::Grapheme, blockText);
					finder.setPosition(posInBlock);
					auto next = finder.toNextBoundary();
					if (next <= posInBlock || next > blockText.size()) {
						next = posInBlock + 1;
					}
					if (next <= line.textStart() + line.textLength()) {
						const auto nextX = line.cursorToX(next);
						const auto curX = line.cursorToX(posInBlock);
						isRtl = (nextX < curX);
						const auto w = std::abs(nextX - curX);
						if (w > 0.5) {
							cellWidth = std::max(fallbackW * 0.5, w);
						}
					}
				}
			} else {
				const auto cr = _edit->cursorRect();
				targetRect = QRectF(cr.left(), cr.top(), 1., std::max(1, cr.height()));
				cellWidth = std::max(qreal(6.), QFontMetricsF(_edit->font()).horizontalAdvance(u'o'));
			}
		}

		const auto windowActive = preview
			|| (_edit->window() && _edit->window()->isActiveWindow());
		caretDelay = _caret.draw(
			p,
			config,
			targetRect,
			cellWidth,
			_edit->palette().color(QPalette::Text),
			st::windowBgActive->c,
			isRtl,
			cursorActive,
			windowActive,
			qreal(0.),
			qreal(vp->width()),
			now);
	}

	_lastCaretDelay = caretDelay;
	_nextCaretPaintTime = (caretDelay > 0) ? (now + caretDelay) : 0;
	const auto nextDelay = anyGlyphs ? crl::time(0) : caretDelay;
	syncTimers(nextDelay);
	return true;
}

LineEditAnimator::LineEditAnimator(not_null<QLineEdit*> edit)
: QObject(edit)
, _edit(edit)
, _animation([this](crl::time) {
	stepAnimation();
	return _animation.animating();
})
, _wakeTimer([this] {
	if (_edit->isVisible()) {
		repaintEdit();
	}
})
, _overlayHideTimer([this] {
	if (_glyphs.empty()) {
		hideOverlay();
	}
}) {
	LineEditRegistry().emplace(edit.get(), this);

	TextAnimationConfigChanges(
	) | rpl::on_next([this] {
		const auto &config = GetTextAnimationConfig();
		if (!config.enabled) {
			_glyphs.clear();
			_caret.reset();
			_animation.stop();
			_wakeTimer.cancel();
			hideOverlay();
		} else {
			if (!config.cursorEnabled) {
				_caret.reset();
			}
			for (auto &g : _glyphs) {
				g.sharpImage = QImage();
				g.blurredImage = QImage();
				g.cachedBlurKey = -1;
			}
			if (!_glyphs.empty()) {
				syncOverlay(true);
			}
		}
		repaintEdit();
	}, _lifetime);
}

LineEditAnimator::~LineEditAnimator() {
	_animation.stop();
	_wakeTimer.cancel();
	_overlayHideTimer.cancel();
	if (_overlay) {
		delete _overlay;
	}
	LineEditRegistry().remove(_edit.get());
}

LineEditAnimator *LineEditAnimator::For(const QLineEdit *edit) {
	const auto i = LineEditRegistry().find(edit);
	return (i != LineEditRegistry().end()) ? i->second : nullptr;
}

bool LineEditAnimator::isEligible(bool hasPreedit) const {
	return !hasPreedit
		&& (_edit->echoMode() == QLineEdit::Normal)
		&& !_edit->isReadOnly()
		&& _edit->inputMask().isEmpty();
}

QRect LineEditAnimator::computeOverlayDirtyRect(
		const TextAnimationConfig &config,
		crl::time now) const {
	if (!_overlay || !_overlay->parentWidget() || _glyphs.empty()) {
		return QRect();
	}
	const auto origin = _edit->mapTo(_overlay->parentWidget(), QPoint(0, 0))
		- _overlay->pos();
	const auto dirty = ComputeGlyphsDirtyRect(_glyphs, origin, config, now);
	return dirty.isEmpty() ? _overlay->rect() : dirty;
}

void LineEditAnimator::invalidateOverlay(const QRect &currDirty) {
	if (!_overlay || !_overlay->isVisible()) {
		_lastOverlayDirtyRect = QRect();
		return;
	}
	const auto updateRect = _lastOverlayDirtyRect
		.united(currDirty)
		.intersected(_overlay->rect());
	_lastOverlayDirtyRect = currDirty.intersected(_overlay->rect());
	if (!updateRect.isEmpty()) {
		_overlay->update(updateRect);
	}
}

void LineEditAnimator::repaintEdit() {
	const auto &config = GetTextAnimationConfig();
	if (!_glyphs.empty()) {
		syncOverlay();
	}
	_edit->update();
	if (_overlay && _overlay->isVisible()) {
		const auto now = _lastPaintNow ? _lastPaintNow : crl::now();
		invalidateOverlay(computeOverlayDirtyRect(config, now));
	}
}

void LineEditAnimator::stepAnimation() {
	if (!_edit->isVisible()) {
		_animation.stop();
		hideOverlay();
		return;
	}
	const auto &config = GetTextAnimationConfig();
	const auto now = crl::now();
	const auto duration = crl::time(std::max(1, config.durationMs));
	const auto textLen = _edit->displayText().size();

	const auto prevCount = _glyphs.size();
	for (auto i = int(_glyphs.size()) - 1; i >= 0; --i) {
		const auto &g = _glyphs[i];
		if (now - g.startTime >= duration
			|| g.start < 0
			|| g.end > textLen
			|| g.start >= g.end) {
			_glyphs.erase(_glyphs.begin() + i);
		}
	}
	const auto expired = (_glyphs.size() != prevCount);
	_lastPaintNow = now;

	if (!_glyphs.empty()) {
		syncOverlay();
	}
	const auto useOverlay = (_overlay && _overlay->isVisible());
	const auto caretDue = (_lastCaretDelay == 0)
		|| (_lastCaretDelay > 0 && now >= _nextCaretPaintTime);

	if (expired || !useOverlay || caretDue) {
		_edit->update();
	}
	if (useOverlay) {
		const auto currDirty = _glyphs.empty()
			? QRect()
			: computeOverlayDirtyRect(config, now);
		invalidateOverlay(currDirty);
		if (_glyphs.empty()) {
			scheduleHideOverlay();
		}
	}
	if (_glyphs.empty() && !caretDue) {
		const auto remaining = (_lastCaretDelay > 0 && _nextCaretPaintTime > now)
			? (_nextCaretPaintTime - now)
			: _lastCaretDelay;
		syncTimers(remaining);
	}
}

void LineEditAnimator::hideOverlay() {
	_overlayHideTimer.cancel();
	_lastOverlayDirtyRect = QRect();
	_lastContentSize = QSize();
	if (_overlay) {
		_overlay->hide();
	}
}

void LineEditAnimator::scheduleHideOverlay() {
	if (_overlay && _overlay->isVisible() && !_overlayHideTimer.isActive()) {
		_overlayHideTimer.callOnce(0);
	}
}

void LineEditAnimator::syncOverlay(bool force) {
	const auto &config = GetTextAnimationConfig();
	const auto contentRect = _edit->rect().marginsRemoved(_lastTextMargins);
	if (_glyphs.empty()
		|| !config.enabled
		|| !isEligible(false)
		|| !_edit->isVisible()
		|| contentRect.width() <= 0
		|| contentRect.height() <= 0) {
		hideOverlay();
		return;
	}
	if (!force
		&& _overlay
		&& _overlay->isVisible()
		&& _overlay->parentWidget()) {
		const auto host = _overlay->parentWidget();
		const auto contentTopLeft = _edit->mapTo(host, contentRect.topLeft());
		if (contentTopLeft == _lastContentPosInHost
			&& contentRect.size() == _lastContentSize) {
			return;
		}
	}
	const auto overflow = ComputeOverflowMargins(config);
	const auto initialDeficit = ComputeOverflowDeficit(
		contentRect,
		_edit->size(),
		overflow);
	if (initialDeficit == 0) {
		hideOverlay();
		return;
	}
	const auto found = FindOverlayHost(
		_edit,
		contentRect,
		_edit,
		overflow,
		initialDeficit);
	if (!found.host || !found.branch) {
		hideOverlay();
		return;
	}
	if (_overlay && _overlay->parentWidget() != found.host) {
		delete _overlay;
	}
	if (!_overlay) {
		_overlay = new GlyphOverlay(
			found.host,
			_edit,
			[this](QPainter &p, const QRect &clip) {
				paintOverlay(p, clip);
			},
			[this] {
				_glyphs.clear();
				_lastOverlayDirtyRect = QRect();
				_lastContentSize = QSize();
				_overlayHideTimer.cancel();
				if (_overlay) {
					_overlay->hide();
				}
			});
	}
	_overlayHideTimer.cancel();
	const auto contentTopLeft = _edit->mapTo(found.host, contentRect.topLeft());
	const auto contentInHost = QRect(contentTopLeft, contentRect.size());
	const auto desiredRect = contentInHost
		.adjusted(-overflow.left, -overflow.top, overflow.right, overflow.bottom)
		.intersected(found.host->rect());
	if (desiredRect.isEmpty()) {
		_overlay->hide();
		_lastOverlayDirtyRect = QRect();
		_lastContentSize = QSize();
		return;
	}
	_lastContentPosInHost = contentTopLeft;
	_lastContentSize = contentRect.size();
	if (_overlay->geometry() != desiredRect) {
		_overlay->setGeometry(desiredRect);
		_lastOverlayDirtyRect = _overlay->rect();
	}
	StackOverlayAbove(_overlay, found.host, found.branch);
	if (!_overlay->isVisible()) {
		_overlay->show();
		_lastOverlayDirtyRect = QRect();
	}
}

void LineEditAnimator::syncTimers(crl::time nextDelay) {
	if (nextDelay == 0) {
		_wakeTimer.cancel();
		if (!_animation.animating()) {
			_animation.start();
		}
	} else if (nextDelay > 0) {
		_animation.stop();
		if (!_wakeTimer.isActive() || _wakeTimer.remainingTime() > nextDelay) {
			_wakeTimer.callOnce(nextDelay);
		}
	} else {
		_animation.stop();
		_wakeTimer.cancel();
	}
}

void LineEditAnimator::onPaletteChanged() {
	for (auto &g : _glyphs) {
		g.sharpImage = QImage();
		g.blurredImage = QImage();
		g.cachedBlurKey = -1;
	}
	repaintEdit();
}

void LineEditAnimator::onFocusChanged(bool focused) {
	if (!focused) {
		_caret.reset();
		if (_glyphs.empty()) {
			syncTimers(-1);
		}
	} else {
		_caret.wake(crl::now());
	}
	repaintEdit();
}

void LineEditAnimator::onCursorMoved() {
	_caret.wake(crl::now());
	if (GetTextAnimationConfig().enabled && GetTextAnimationConfig().cursorEnabled) {
		repaintEdit();
	}
}

void LineEditAnimator::shiftGlyphs(int pos, int removed, int added) {
	const auto oldEnd = pos + removed;
	const auto delta = added - removed;
	for (auto i = int(_glyphs.size()) - 1; i >= 0; --i) {
		auto &g = _glyphs[i];
		if (g.end <= pos) {
			continue;
		}
		if (g.start >= oldEnd) {
			g.start += delta;
			g.end += delta;
		} else {
			_glyphs.erase(_glyphs.begin() + i);
		}
	}
}

void LineEditAnimator::spawnGlyphs(
		const QString &text,
		int from,
		int till,
		crl::time now) {
	const auto length = text.size();
	if (from >= till || length <= 0) {
		return;
	}
	auto finder = QTextBoundaryFinder(QTextBoundaryFinder::Grapheme, text);
	const auto start = SnapGraphemeFloor(finder, from, length);
	const auto end = SnapGraphemeCeil(finder, till, length);
	if (end - start > kMaxAnimatedPasteLength) {
		return;
	}
	auto pos = start;
	while (pos < end && int(_glyphs.size()) < kMaxAnimatingGlyphs) {
		finder.setPosition(pos);
		auto next = finder.toNextBoundary();
		if (next <= pos || next > end) {
			next = std::min(pos + 1, end);
		}
		if (!IsBlankCluster(text, pos, next)) {
			_glyphs.push_back(AnimatingGlyph{
				.start = pos,
				.end = next,
				.startTime = now,
			});
		}
		pos = next;
	}
}

void LineEditAnimator::onTextChanged(const QString &text) {
	if (text.isEmpty()) {
		_glyphs.clear();
		hideOverlay();
	}
}

void LineEditAnimator::onTextEdited(
		const QString &wasText,
		const QString &nowText) {
	const auto &config = GetTextAnimationConfig();
	if (!config.enabled || !isEligible(false) || !_edit->isVisible()) {
		if (!config.enabled) {
			_glyphs.clear();
			hideOverlay();
		}
		return;
	}
	if (nowText == wasText) {
		return;
	}
	const auto diff = ComputeTextDiff(wasText, nowText);
	shiftGlyphs(diff.pos, diff.removed, diff.added);

	const auto now = crl::now();
	if (diff.added > 0 && diff.added <= kMaxAnimatedPasteLength) {
		spawnGlyphs(nowText, diff.pos, diff.pos + diff.added, now);
	}
	_caret.wake(now);
	if (!_glyphs.empty() || config.cursorEnabled) {
		repaintEdit();
	}
}

bool LineEditAnimator::wantsCustomPaint(bool hasPreedit) const {
	const auto &config = GetTextAnimationConfig();
	if (!config.enabled || !isEligible(hasPreedit)) {
		return false;
	}
	return config.cursorEnabled || !_glyphs.empty();
}

void LineEditAnimator::paintOverlay(QPainter &p, const QRect &clipRect) {
	const auto &config = GetTextAnimationConfig();
	if (!config.enabled
		|| !isEligible(false)
		|| !_edit->isVisible()
		|| _glyphs.empty()
		|| !_overlay
		|| !_overlay->parentWidget()) {
		return;
	}
	const auto text = _edit->displayText();
	auto layout = QTextLayout(text, _edit->font());
	auto line = QTextLine();
	auto metrics = LineEditLayoutMetrics();
	auto hscroll = _hscroll;
	BuildLineEditLayout(
		_edit,
		text,
		_lastTextMargins,
		layout,
		line,
		metrics,
		hscroll,
		false);
	if (metrics.contentRect.width() <= 0 || metrics.contentRect.height() <= 0) {
		return;
	}

	const auto host = _overlay->parentWidget();
	const auto editOriginInOverlay = _edit->mapTo(host, QPoint(0, 0)) - _overlay->pos();
	const auto contentInOverlay = metrics.contentRect.translated(editOriginInOverlay);
	const auto overflow = ComputeOverflowMargins(config);
	const auto allowLeft = (_hscroll <= 0);
	const auto allowRight = (metrics.widthUsed - _hscroll <= metrics.lineRect.width() + 1);
	const auto glyphClip = contentInOverlay.adjusted(
		allowLeft ? -overflow.left : 0,
		-overflow.top,
		allowRight ? overflow.right : 0,
		overflow.bottom);

	const auto clip = clipRect.intersected(glyphClip);
	if (clip.isEmpty()) {
		return;
	}
	p.setClipRect(clip);
	p.translate(editOriginInOverlay);

	const auto now = _lastPaintNow ? _lastPaintNow : crl::now();
	PaintLineEditGlyphs(
		p,
		metrics,
		_glyphs,
		config,
		_overlay->devicePixelRatioF(),
		now);
}

void LineEditAnimator::paint(
		QPainter &p,
		const QRect &clipRect,
		const QMargins &textMargins) {
	_lastTextMargins = textMargins;
	const auto &config = GetTextAnimationConfig();
	const auto now = crl::now();
	const auto dpr = _edit->devicePixelRatioF();
	const auto text = _edit->displayText();
	const auto duration = crl::time(std::max(1, config.durationMs));

	for (auto i = int(_glyphs.size()) - 1; i >= 0; --i) {
		const auto &g = _glyphs[i];
		if (now - g.startTime >= duration
			|| g.start < 0
			|| g.end > text.size()
			|| g.start >= g.end) {
			_glyphs.erase(_glyphs.begin() + i);
		}
	}

	auto layout = QTextLayout(text, _edit->font());
	if (!_glyphs.empty()) {
		auto hideFormats = QVector<QTextLayout::FormatRange>();
		const auto hiddenRanges = CollectHiddenTextRanges(_glyphs);
		for (const auto &range : hiddenRanges) {
			auto hideRange = QTextLayout::FormatRange();
			hideRange.start = range.start;
			hideRange.length = range.end - range.start;
			hideRange.format.setForeground(QBrush(Qt::transparent));
			hideRange.format.setUnderlineColor(Qt::transparent);
			hideFormats.append(hideRange);
		}
		layout.setFormats(hideFormats);
	}
	auto line = QTextLine();
	auto metrics = LineEditLayoutMetrics();
	const auto oldHscroll = _hscroll;
	BuildLineEditLayout(
		_edit,
		text,
		textMargins,
		layout,
		line,
		metrics,
		_hscroll,
		true);

	const auto &r = metrics.contentRect;
	if (r.width() <= 0 || r.height() <= 0) {
		syncTimers(-1);
		scheduleHideOverlay();
		return;
	}
	if (_hscroll != oldHscroll) {
		_caret.shiftBy(QPointF(oldHscroll - _hscroll, 0.));
	}

	const auto cursorPos = std::clamp(_edit->cursorPosition(), 0, text.size());
	const auto &topLeft = metrics.topLeft;
	const auto lineHeight = metrics.lineHeight;
	const auto fontSize = metrics.fontSize;
	const auto editFont = _edit->font();
	const auto defaultColor = _edit->palette().color(QPalette::Text);
	const auto hasSel = _edit->hasSelectedText();
	const auto selStart = hasSel ? _edit->selectionStart() : -1;
	const auto selEnd = hasSel ? (selStart + _edit->selectedText().size()) : -1;
	const auto selCg = _edit->hasFocus() ? QPalette::Active : QPalette::Inactive;
	const auto selColor = hasSel
		? _edit->palette().color(selCg, QPalette::HighlightedText)
		: QColor();

	for (auto i = int(_glyphs.size()) - 1; i >= 0; --i) {
		auto &g = _glyphs[i];
		if (!line.isValid()) {
			_glyphs.erase(_glyphs.begin() + i);
			continue;
		}
		const auto x0 = line.cursorToX(g.start);
		const auto x1 = line.cursorToX(g.end);
		const auto left = topLeft.x() + std::min(x0, x1);
		const auto right = topLeft.x() + std::max(x0, x1);
		const auto top = topLeft.y() + line.y();
		const auto newRect = QRectF(
			left,
			top,
			std::max(qreal(1.), right - left),
			lineHeight);
		const auto clusterText = text.mid(g.start, g.end - g.start);
		const auto color = (hasSel && g.start >= selStart && g.end <= selEnd)
			? selColor
			: defaultColor;
		if (std::abs(newRect.width() - g.rect.width()) > 0.5
			|| std::abs(newRect.height() - g.rect.height()) > 0.5
			|| clusterText != g.text
			|| editFont != g.font
			|| color != g.color) {
			g.sharpImage = QImage();
			g.blurredImage = QImage();
			g.cachedBlurKey = -1;
		}
		g.text = clusterText;
		g.font = editFont;
		g.color = color;
		g.rect = newRect;
		g.baseline = top + line.ascent();
		g.fontSize = fontSize;
	}
	_lastPaintNow = now;

	const auto selections = BuildLineEditSelections(_edit);
	const auto paintClip = r.intersected(clipRect);

	p.save();
	p.setPen(defaultColor);

	p.save();
	p.setClipRect(paintClip, Qt::IntersectClip);
	layout.draw(&p, topLeft, selections, paintClip);
	p.restore();

	const auto useOverlay = (_overlay && _overlay->isVisible());
	auto anyGlyphs = false;
	if (!_glyphs.empty()) {
		anyGlyphs = true;
		if (!useOverlay) {
			p.save();
			auto inlineClip = _edit->rect().intersected(clipRect);
			if (_hscroll > 0) {
				inlineClip.setLeft(std::max(inlineClip.left(), r.left()));
			}
			if (metrics.widthUsed - _hscroll > metrics.lineRect.width() + 1) {
				inlineClip.setRight(std::min(inlineClip.right(), r.right()));
			}
			p.setClipRect(inlineClip, Qt::IntersectClip);
			PaintLineEditGlyphs(
				p,
				metrics,
				_glyphs,
				config,
				dpr,
				now);
			p.restore();
		}
	} else if (useOverlay) {
		scheduleHideOverlay();
	}

	p.setClipRect(paintClip, Qt::IntersectClip);

	auto caretDelay = crl::time(-1);
	if (config.cursorEnabled) {
		const auto cursorActive = _edit->hasFocus()
			&& _edit->isEnabled()
			&& !_edit->hasSelectedText();
		auto targetRect = QRectF();
		auto cellWidth = qreal(8.);
		auto isRtl = false;

		if (cursorActive && line.isValid()) {
			const auto cx = topLeft.x() + line.cursorToX(cursorPos);
			const auto top = topLeft.y() + line.y();
			targetRect = QRectF(cx, top, 1., lineHeight);

			const auto fallbackW = std::max(qreal(6.), QFontMetricsF(_edit->font()).horizontalAdvance(u'o'));
			cellWidth = fallbackW;
			if (cursorPos < text.size()) {
				auto finder = QTextBoundaryFinder(QTextBoundaryFinder::Grapheme, text);
				finder.setPosition(cursorPos);
				auto next = finder.toNextBoundary();
				if (next <= cursorPos || next > text.size()) {
					next = cursorPos + 1;
				}
				const auto nextX = line.cursorToX(next);
				const auto curX = line.cursorToX(cursorPos);
				isRtl = (nextX < curX);
				const auto w = std::abs(nextX - curX);
				if (w > 0.5) {
					cellWidth = std::max(fallbackW * 0.5, w);
				}
			}
		}

		const auto windowActive = _edit->window() && _edit->window()->isActiveWindow();
		caretDelay = _caret.draw(
			p,
			config,
			targetRect,
			cellWidth,
			_edit->palette().color(QPalette::Text),
			st::windowBgActive->c,
			isRtl,
			cursorActive,
			windowActive,
			qreal(r.left()),
			qreal(r.right() + 1),
			now);
	} else if (_edit->hasFocus()
		&& _edit->isEnabled()
		&& !_edit->hasSelectedText()
		&& line.isValid()) {
		layout.drawCursor(&p, topLeft, cursorPos, 1);
	}

	p.restore();

	_lastCaretDelay = caretDelay;
	_nextCaretPaintTime = (caretDelay > 0) ? (now + caretDelay) : 0;
	const auto nextDelay = anyGlyphs ? crl::time(0) : caretDelay;
	syncTimers(nextDelay);
}

} // namespace Opex
