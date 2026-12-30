#include "opex/opex_input_animator.h"

#include "base/flat_map.h"
#include "styles/palette.h"
#include "ui/painter.h"
#include "ui/style/style_core_scale.h"

#include <QtCore/QEvent>
#include <QtCore/QTextBoundaryFinder>
#include <QtCore/QUrl>
#include <QtCore/QtMath>
#include <QtGui/QAbstractTextDocumentLayout>
#include <QtGui/QFontMetricsF>
#include <QtGui/QLinearGradient>
#include <QtGui/QPaintEvent>
#include <QtGui/QPainterPath>
#include <QtGui/QPen>
#include <QtGui/QPolygonF>
#include <QtGui/QTextBlock>
#include <QtGui/QTextCursor>
#include <QtGui/QTextDocument>
#include <QtGui/QTextFormat>
#include <QtGui/QTextLayout>
#include <QtGui/QWindow>
#include <QtWidgets/QAbstractScrollArea>
#include <QtWidgets/QApplication>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QScrollBar>
#include <QtWidgets/QStyle>
#include <QtWidgets/QStyleOptionFrame>
#include <QtWidgets/QTextEdit>

#include <algorithm>
#include <cmath>
#include <optional>

namespace Opex {
namespace {

constexpr auto kMaxAnimatingGlyphs = 160;
constexpr auto kMaxAnimatedPasteLength = 80;
constexpr auto kMaxGhosts = 160;
constexpr auto kMaxAnimatedDeletionLength = 160;
constexpr auto kMaxSnapshotClusters = 512;
constexpr auto kMaxParticles = 400;
constexpr auto kMaxGlyphImageSide = 1024;
constexpr auto kMaxBlurScratchPixels = size_t(262144);

template <typename T>
void ReleaseVector(std::vector<T> &vec) {
	std::vector<T>().swap(vec);
}

[[nodiscard]] bool WidgetWindowPaintable(const QWidget *widget) {
	if (!widget || !widget->isVisible()) {
		return false;
	}
	const auto window = widget->window();
	if (!window || window->isMinimized()) {
		return false;
	}
	if (const auto handle = window->windowHandle(); handle && !handle->isExposed()) {
		return false;
	}
	return true;
}
constexpr auto kSweepFromChars = 5;
constexpr auto kSweepBaseMs = crl::time(260);
constexpr auto kSweepStepMs = crl::time(14);
constexpr auto kSweepMaxMs = crl::time(900);
constexpr auto kBlinkPeriodMs = crl::time(1000);
constexpr auto kBlinkHoldMs = crl::time(300);
constexpr auto kBlinkFadeMs = crl::time(200);
constexpr auto kRainbowPeriodMs = crl::time(4000);
constexpr auto kRainbowStepMs = crl::time(50);
constexpr auto kTrailDurationMs = crl::time(220);
constexpr auto kTrailSampleIntervalMs = crl::time(12);
constexpr auto kTrailAlpha = 0.45;
constexpr auto kStretchDip = 15.;
constexpr auto kJumpMs = crl::time(260);
constexpr auto kHopMs = crl::time(480);
constexpr auto kHopGather = 0.3;
constexpr auto kHopSquash = 0.3;
constexpr auto kDiveMs = crl::time(340);
constexpr auto kPulseMs = crl::time(190);
constexpr auto kStretchMs = crl::time(420);
constexpr auto kSelectionFollow = 0.24;
constexpr auto kSelectionCrawl = 0.35;
constexpr auto kSelectionSettle = 0.01;
constexpr auto kSelectionStemDip = 3.0;
constexpr auto kSelectionRadiusDip = 6.0;
constexpr auto kSelectionSpread = 1.5;
constexpr auto kSelectionBaseAlpha = 0.30;
constexpr auto kSelectionSolidAlpha = 0.85;
constexpr auto kSelectionInset = 0.1;
constexpr auto kMaxBlurSigmaDip = 2.8;
constexpr auto kSlideDistanceDip = 7.;
constexpr auto kWaveStepMs = crl::time(14);
constexpr auto kWaveMaxMs = crl::time(420);
constexpr auto kGhostDurationShare = 0.65;
constexpr auto kFlowFollow = 0.26;
constexpr auto kFlowSettle = 0.4;
constexpr auto kFlowLiftDip = 5.;
constexpr auto kRevealMs = crl::time(240);
constexpr auto kRevealStepMs = crl::time(45);
constexpr auto kRevealMaxDelayMs = crl::time(360);
constexpr auto kWideCaretAlpha = 0.45;
constexpr auto kRotateDegrees = -15.;
constexpr auto kBlockCaretAlpha = 0.38;
constexpr auto kPi = 3.14159265358979323846;
constexpr auto kTwoPi = kPi * 2.;
constexpr auto kParticleSpreadX = 1.3;
constexpr auto kParticleSpreadY = 1.25;
constexpr auto kParticleVelocityScale = 0.65;
constexpr auto kMaxOutlineSampleCells = 24;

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

[[nodiscard]] float64 SpringEasing(float64 t) {
	t = Clamp01(t);
	const auto wave = std::exp(-4.5 * t) * std::cos(5.4 * t);
	const auto end = std::exp(-4.5) * std::cos(5.4);
	return 1. - wave + end * t;
}

[[nodiscard]] float64 WaveEasing(
		crl::time start,
		crl::time duration,
		crl::time now) {
	if (start == 0 || duration <= 0) {
		return 0.;
	}
	const auto progress = float64(now - start) / float64(duration);
	if (progress >= 1.) {
		return 0.;
	}
	return std::sin(std::max(0., progress) * kPi);
}

[[nodiscard]] bool HasPropertyOnSelfOrParent(
		const QWidget *widget,
		const char *name) {
	if (!widget) {
		return false;
	}
	if (widget->property(name).toBool()) {
		return true;
	}
	if (const auto parent = widget->parentWidget()) {
		return parent->property(name).toBool();
	}
	return false;
}

[[nodiscard]] QColor MixColor(
		const QColor &from,
		const QColor &to,
		float64 amount) {
	const auto t = Clamp01(amount);
	return QColor(
		std::clamp(int(std::lround(from.red() + (to.red() - from.red()) * t)), 0, 255),
		std::clamp(int(std::lround(from.green() + (to.green() - from.green()) * t)), 0, 255),
		std::clamp(int(std::lround(from.blue() + (to.blue() - from.blue()) * t)), 0, 255),
		from.alpha());
}

[[nodiscard]] QColor LightenColor(const QColor &color, float64 amount) {
	return MixColor(color, QColor(255, 255, 255), amount);
}

[[nodiscard]] QColor WithAlphaF(const QColor &color, float64 alpha) {
	auto result = color;
	result.setAlphaF(Clamp01(alpha));
	return result;
}

[[nodiscard]] bool PaintsOnDark(const QColor &textColor) {
	return textColor.lightnessF() >= 0.5;
}

enum SnowShape : int {
	kSnowPowder = 0,
	kSnowStar = 1,
	kSnowFern = 2,
	kSnowPlate = 3,
};

enum SakuraShape : int {
	kSakuraFlake = 0,
	kSakuraPetal = 1,
	kSakuraFlower = 2,
};

// Unit petal: a narrow base at the bottom and a notched tip at the top.
[[nodiscard]] const QPainterPath &SakuraPetalPath() {
	static const auto path = [] {
		auto p = QPainterPath();
		p.moveTo(0., 0.5);
		p.cubicTo(-0.16, 0.34, -0.50, 0.12, -0.45, -0.18);
		p.cubicTo(-0.41, -0.40, -0.23, -0.53, -0.11, -0.49);
		p.quadTo(-0.04, -0.46, 0., -0.32);
		p.quadTo(0.04, -0.46, 0.11, -0.49);
		p.cubicTo(0.23, -0.53, 0.41, -0.40, 0.45, -0.18);
		p.cubicTo(0.50, 0.12, 0.16, 0.34, 0., 0.5);
		p.closeSubpath();
		return p;
	}();
	return path;
}

// Unit-radius crystals, stroked by the caller.
[[nodiscard]] const QPainterPath &SnowCrystalPath(int shape) {
	static const auto make = [](
			std::initializer_list<std::pair<qreal, qreal>> branches,
			qreal plate) {
		auto p = QPainterPath();
		const auto at = [](qreal radius, qreal degrees) {
			const auto angle = degrees * kPi / 180.;
			return QPointF(std::cos(angle), std::sin(angle)) * radius;
		};
		for (auto arm = 0; arm < 6; ++arm) {
			const auto angle = arm * 60. + 30.;
			p.moveTo(at(plate, angle));
			p.lineTo(at(1., angle));
			for (const auto &[from, length] : branches) {
				const auto root = at(from, angle);
				p.moveTo(root + at(length, angle - 55.));
				p.lineTo(root);
				p.lineTo(root + at(length, angle + 55.));
			}
		}
		if (plate > 0.) {
			p.moveTo(at(plate, 30.));
			for (auto arm = 1; arm < 6; ++arm) {
				p.lineTo(at(plate, arm * 60. + 30.));
			}
			p.closeSubpath();
		}
		return p;
	};
	static const auto star = make({ { 0.58, 0.26 } }, 0.);
	static const auto fern = make({ { 0.36, 0.30 }, { 0.66, 0.25 } }, 0.);
	static const auto plate = make({ { 0.62, 0.30 } }, 0.30);
	return (shape == kSnowFern) ? fern : (shape == kSnowPlate) ? plate : star;
}

[[nodiscard]] QColor SnowColor(qreal shade, bool dark) {
	// Pale flakes vanish on a light field, so there they turn icy blue.
	return dark
		? MixColor(QColor(0xFF, 0xFF, 0xFF), QColor(0xB4, 0xDC, 0xFF), shade)
		: MixColor(QColor(0x3E, 0x97, 0xDC), QColor(0x8C, 0xC8, 0xF2), shade);
}

void PaintSnowflake(
		QPainter &p,
		const DeletionParticle &pt,
		qreal size,
		float64 alpha) {
	const auto color = SnowColor(pt.shade, PaintsOnDark(pt.color));
	if (pt.shape == kSnowPowder) {
		const auto radius = size * 0.5;
		p.setPen(Qt::NoPen);
		p.setBrush(WithAlphaF(color, alpha * 0.18));
		p.drawEllipse(QPointF(pt.x, pt.y), radius * 1.9, radius * 1.9);
		p.setBrush(WithAlphaF(color, alpha * 0.9));
		p.drawEllipse(QPointF(pt.x, pt.y), radius, radius);
		return;
	}
	const auto radius = std::max(qreal(1.), size * 0.5);
	const auto stroke = std::max(0.85 * style::Scale() / 100., size * 0.075);
	p.save();
	p.translate(pt.x, pt.y);
	p.rotate(pt.rotation);
	p.scale(radius, radius * (0.45 + 0.55 * std::abs(std::cos(pt.flip))));
	p.setPen(QPen(
		WithAlphaF(color, alpha),
		stroke / radius,
		Qt::SolidLine,
		Qt::RoundCap,
		Qt::RoundJoin));
	p.setBrush(Qt::NoBrush);
	p.drawPath(SnowCrystalPath(pt.shape));
	p.restore();
}

void PaintSakura(
		QPainter &p,
		const DeletionParticle &pt,
		qreal size,
		float64 alpha) {
	const auto dark = PaintsOnDark(pt.color);
	const auto turn = std::cos(pt.flip);
	const auto base = MixColor(
		dark ? QColor(0xF2, 0x86, 0xAE) : QColor(0xE2, 0x5C, 0x8C),
		dark ? QColor(0xFA, 0xA6, 0xC4) : QColor(0xF0, 0x82, 0xA8),
		pt.shade);
	const auto tip = MixColor(
		dark ? QColor(0xFF, 0xE2, 0xEC) : QColor(0xFF, 0xB4, 0xCD),
		dark ? QColor(0xFF, 0xD0, 0xE0) : QColor(0xFF, 0xCB, 0xDC),
		pt.shade);
	const auto petal = [&](qreal width, qreal height, qreal deepen) {
		auto gradient = QLinearGradient(0., 0.5, 0., -0.5);
		gradient.setColorAt(0., WithAlphaF(base, alpha));
		gradient.setColorAt(
			0.75,
			WithAlphaF(MixColor(tip, base, deepen), alpha));
		p.save();
		p.scale(width, height);
		p.setPen(Qt::NoPen);
		p.setBrush(gradient);
		p.drawPath(SakuraPetalPath());
		p.restore();
	};
	p.save();
	p.translate(pt.x, pt.y);
	p.rotate(pt.rotation);
	if (pt.shape == kSakuraFlower) {
		p.scale(1., 0.6 + 0.4 * std::abs(turn));
		const auto length = size * 0.5;
		for (auto i = 0; i < 5; ++i) {
			p.save();
			p.rotate(i * 72.);
			p.translate(0., -length * 0.5);
			petal(length * 0.92, length, 0.);
			p.restore();
		}
		p.setPen(Qt::NoPen);
		p.setBrush(WithAlphaF(QColor(0xFF, 0xD8, 0x7A), alpha));
		p.drawEllipse(QPointF(), size * 0.075, size * 0.075);
	} else {
		// The petal shows its darker underside for half of each tumble.
		petal(
			size * 0.86 * (0.26 + 0.74 * std::abs(turn)),
			size,
			(turn < 0.) ? 0.38 : 0.);
	}
	p.restore();
}

void PaintParticle(QPainter &p, const DeletionParticle &pt, float64 alpha) {
	switch (static_cast<ParticleStyle>(pt.style)) {
	case ParticleStyle::Snow:
	case ParticleStyle::Sakura: {
		const auto grown = 1. - std::pow(1. - Clamp01(pt.time / 9.), 3.);
		const auto size = pt.size
			* (0.35 + 0.65 * grown)
			* (0.72 + 0.28 * SmoothStep(pt.life * 2.));
		if (pt.style == int(ParticleStyle::Snow)) {
			PaintSnowflake(p, pt, size, alpha);
		} else {
			PaintSakura(p, pt, size, alpha);
		}
		break;
	}
	case ParticleStyle::Letters:
	case ParticleStyle::Fall: {
		const auto size = std::max(qreal(4.), pt.size);
		const auto shrink = (pt.style == int(ParticleStyle::Fall))
			? 1.
			: (0.55 + 0.45 * pt.life);
		auto font = pt.font;
		font.setPixelSize(std::max(4, int(std::lround(size))));
		const auto adv = QFontMetricsF(font).horizontalAdvance(pt.text);
		p.save();
		p.setRenderHint(QPainter::TextAntialiasing, true);
		p.translate(pt.x, pt.y);
		p.rotate(pt.rotation);
		p.scale(shrink, shrink);
		p.setFont(font);
		p.setPen(WithAlphaF(pt.color, alpha));
		p.drawText(QPointF(-adv * 0.5, size * 0.35), pt.text);
		p.restore();
		break;
	}
	case ParticleStyle::Dust:
	default: {
		const auto flickerMul = (pt.flicker <= 0.)
			? 1.
			: (0.80 + 0.20 * std::sin(pt.time * pt.flicker + pt.flickerPhase));
		const auto a = alpha * flickerMul;
		const auto radius = std::max(
			qreal(0.8),
			pt.size * (0.50 + 0.40 * (1. - pt.life)) * 0.5);
		p.setPen(Qt::NoPen);
		p.setBrush(WithAlphaF(LightenColor(pt.color, 0.30), a * 0.32));
		p.drawEllipse(QPointF(pt.x, pt.y), radius * 2.0, radius * 2.0);
		p.setBrush(WithAlphaF(pt.color, a * 0.88));
		p.drawEllipse(QPointF(pt.x, pt.y), radius, radius);
		if (pt.life > 0.5) {
			p.setBrush(WithAlphaF(LightenColor(pt.color, 0.70), a * (pt.life - 0.5) * 1.7));
			p.drawEllipse(QPointF(pt.x, pt.y), radius * 0.45, radius * 0.45);
		}
		break;
	}
	}
}

struct ParticleMix {
	qreal main = 1.;
	qreal fine = 0.;
};

// Large shapes stay sparse and the fine ones keep the text dissolving.
[[nodiscard]] ParticleMix ComputeParticleMix(int style, int amount, bool sweep) {
	const auto count = qreal(std::max(1, amount));
	switch (static_cast<ParticleStyle>(style)) {
	case ParticleStyle::Snow:
		return sweep
			? ParticleMix{ count * 0.24, count * 0.8 }
			: ParticleMix{ count * 0.5, count };
	case ParticleStyle::Sakura:
		return sweep
			? ParticleMix{ count * 0.24, count * 0.28 }
			: ParticleMix{ count * 0.5, count * 0.4 };
	case ParticleStyle::Letters:
		return { count * (sweep ? 0.4 : 0.6), 0. };
	case ParticleStyle::Fall:
		return { 1., 0. };
	case ParticleStyle::Dust:
	default:
		return { sweep ? std::min(count * 3., 24.) : count, 0. };
	}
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

// A rebound can reverse motion, but should never dim a letter again.
[[nodiscard]] float64 GlyphShown(int mode, float64 t) {
	return (mode == int(TextAnimEasing::Linear))
		? t
		: SmoothStep(t * (2. - t));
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
		const auto u = t * t * (2. - t) - 1.;
		return 1. + c3 * u * u * u + c1 * u * u;
	}
	case TextAnimEasing::Elastic: {
		if (t <= 0. || t >= 1.) {
			return t;
		}
		t = t * t * (2. - t);
		return std::pow(2., -10. * t)
			* std::sin((t * 10. - 0.75) * (2. * kPi / 3.))
			+ 1.;
	}
	case TextAnimEasing::Bounce:
		return BounceOut(t);
	case TextAnimEasing::Soft:
	default:
		return GlyphShown(mode, t);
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
	const auto hsv = base.toHsv();
	const auto hue = float(now % kRainbowPeriodMs) / float(kRainbowPeriodMs);
	return QColor::fromHsvF(
		std::clamp(hue, 0.f, 0.9999f),
		std::max(hsv.hsvSaturationF(), 0.6f),
		std::max(hsv.valueF(), 0.8f),
		hsv.alphaF());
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
	if (tmp.capacity() > kMaxBlurScratchPixels) {
		ReleaseVector(tmp);
	}
	return dst;
}

template <typename Glyph>
void EnsureTextGlyphImage(Glyph &glyph, qreal dpr) {
	if (!glyph.sharpImage.isNull() && qFuzzyCompare(glyph.imageDpr, dpr)) {
		return;
	}
	if (glyph.text.isEmpty() || glyph.rect.isEmpty()) {
		return;
	}
	const auto pad = MaxBlurPadLogical();
	const auto padPx = int(std::ceil(pad * dpr));
	const auto leftPx = glyph.rect.left() * dpr;
	const auto topPx = glyph.rect.top() * dpr;
	const auto fracXPx = leftPx - std::floor(leftPx);
	const auto baseInImgPx = padPx + (glyph.baseline * dpr - std::floor(topPx));
	const auto imgW = int(std::ceil(glyph.rect.width() * dpr)) + padPx * 2 + 2;
	const auto imgH = int(std::ceil(glyph.rect.height() * dpr)) + padPx * 2 + 2;
	if (imgW <= 0
		|| imgH <= 0
		|| imgW > kMaxGlyphImageSide
		|| imgH > kMaxGlyphImageSide) {
		return;
	}
	auto img = QImage(imgW, imgH, QImage::Format_ARGB32_Premultiplied);
	img.setDevicePixelRatio(dpr);
	img.fill(Qt::transparent);
	{
		auto gp = QPainter(&img);
		gp.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing);
		gp.setFont(glyph.font);
		gp.setPen(glyph.color);
		gp.drawText(
			QPointF((padPx + fracXPx) / dpr, baseInImgPx / dpr),
			glyph.text);
	}
	glyph.sharpImage = std::move(img);
	glyph.blurredImage = QImage();
	glyph.imageDpr = dpr;
	glyph.imagePad = pad;
	glyph.cachedBlurKey = -1;
}

template <typename Glyph>
[[nodiscard]] QPointF TextGlyphImageOrigin(const Glyph &glyph, qreal dpr) {
	const auto padPx = int(std::ceil(glyph.imagePad * dpr));
	return QPointF(
		(std::floor(glyph.rect.left() * dpr) - padPx) / dpr,
		(std::floor(glyph.rect.top() * dpr) - padPx) / dpr);
}

template <typename Glyph>
[[nodiscard]] const QImage &GetBlurredGlyphImage(
		Glyph &glyph,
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

[[nodiscard]] crl::time GhostDuration(const TextAnimationConfig &config) {
	return std::max(
		crl::time(1),
		crl::time(std::lround(config.durationMs * kGhostDurationShare)));
}

// Leaving starts at once and never waits for the appearance curve.
[[nodiscard]] float64 GhostShown(
		const GhostGlyph &ghost,
		const TextAnimationConfig &config,
		crl::time now) {
	const auto left = 1. - Clamp01(
		float64(now - ghost.startTime) / float64(GhostDuration(config)));
	return left * left;
}

[[nodiscard]] crl::time WaveDelay(int index, int count) {
	if (count < kSweepFromChars) {
		return 0;
	}
	const auto total = std::min(kWaveMaxMs, count * kWaveStepMs);
	return total * index / count;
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
	const auto extraTransform = ((config.scale || config.rotate) ? 10. : 4.)
		* scaleFactor;
	const auto baseReach = 5. * scaleFactor;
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
			const auto shown = GlyphShown(config.easing, t);
			if (slideDist != 0.) {
				r = r.translated(0., -slideDist * (1. - eased)).united(g.rect);
			}
			const auto blurReach = (config.blur && shown < 1.)
				? std::max(
					baseReach,
					std::ceil((1. - shown) * kMaxBlurSigmaDip * 2.5 * scaleFactor) + 6.)
				: baseReach;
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

[[nodiscard]] QRect ComputeGhostsDirtyRect(
		const std::vector<GhostGlyph> &ghosts,
		const QPoint &originInOverlay,
		const TextAnimationConfig &config,
		crl::time now) {
	if (ghosts.empty()) {
		return QRect();
	}
	const auto slideDist = config.slide
		? style::ConvertScaleExact(kSlideDistanceDip)
		: 0.;
	const auto scaleFactor = style::Scale() / 100.;
	const auto extraTransform = (config.scale || config.rotate) ? 10. : 4.;
	auto unionRect = QRectF();

	for (const auto &g : ghosts) {
		if (g.rect.isEmpty()) {
			continue;
		}
		auto r = g.rect;
		if (g.wipeDuration > 0) {
			const auto pad = std::max(qreal(4.), g.fontSize * 0.25) + 4.;
			r = r.adjusted(-pad, -pad, pad, pad);
		} else if (g.isEmoji) {
			const auto pad = extraTransform;
			r = r.adjusted(-pad, -pad, pad, pad);
		} else {
			const auto shown = GhostShown(g, config, now);
			if (!g.still && slideDist != 0.) {
				r.translate(0., -slideDist * (1. - shown));
			}
			const auto blurReach = (config.blur && shown < 1.)
				? (std::ceil((1. - shown) * kMaxBlurSigmaDip * 2.5 * scaleFactor) + 6.)
				: 5.;
			const auto pad = blurReach + (g.still ? 4. : extraTransform);
			r = r.adjusted(-pad, -pad, pad, pad);
		}
		unionRect = unionRect.isEmpty() ? r : unionRect.united(r);
	}
	if (unionRect.isEmpty()) {
		return QRect();
	}
	return unionRect.translated(originInOverlay).toAlignedRect();
}

void PaintGhosts(
		QPainter &p,
		std::vector<GhostGlyph> &ghosts,
		const TextAnimationConfig &config,
		qreal dpr,
		crl::time now) {
	if (ghosts.empty()) {
		return;
	}
	const auto slideDist = config.slide
		? style::ConvertScaleExact(kSlideDistanceDip)
		: 0.;

	for (auto &g : ghosts) {
		if (g.rect.isEmpty()) {
			continue;
		}
		p.save();
		if (g.wipeDuration > 0) {
			const auto wiped = (now <= g.startTime)
				? 0.
				: Clamp01(float64(now - g.startTime) / float64(g.wipeDuration));
			if (wiped >= 1.) {
				p.restore();
				continue;
			}
			const auto soft = std::max(qreal(2.), g.fontSize * 0.22);
			const auto passed = (g.rect.width() + soft * 2.) * wiped;
			const auto edge = g.wipeBack
				? (g.rect.right() + soft - passed)
				: (g.rect.left() - soft + passed);
			const auto from = g.wipeBack ? (g.rect.left() - soft) : edge;
			const auto till = g.wipeBack ? edge : (g.rect.right() + soft);
			if (g.isEmoji) {
				if (!g.emojiPixmap.isNull() && till > from) {
					p.setClipRect(
						QRectF(from, g.rect.top(), till - from, g.rect.height()),
						Qt::IntersectClip);
					p.setRenderHint(QPainter::SmoothPixmapTransform, true);
					p.drawPixmap(g.rect, g.emojiPixmap, QRectF(g.emojiPixmap.rect()));
				}
			} else if (!g.text.isEmpty() && till + soft > from) {
				p.setClipRect(
					QRectF(from - soft, g.rect.top() - 2., till - from + soft * 2., g.rect.height() + 4.),
					Qt::IntersectClip);
				auto grad = QLinearGradient(edge - soft, 0., edge + soft, 0.);
				grad.setSpread(QGradient::PadSpread);
				grad.setColorAt(g.wipeBack ? 1. : 0., WithAlphaF(g.color, 0.));
				grad.setColorAt(g.wipeBack ? 0. : 1., g.color);
				p.setRenderHint(QPainter::TextAntialiasing, true);
				p.setFont(g.font);
				p.setPen(QPen(QBrush(grad), 0.));
				p.drawText(QPointF(g.rect.left(), g.baseline), g.text);
			}
			p.restore();
			continue;
		}

		const auto shown = GhostShown(g, config, now);
		if (shown <= 0.) {
			p.restore();
			continue;
		}
		if (g.isEmoji) {
			const auto alpha = Clamp01(shown * 1.4);
			if (alpha > 0.004 && !g.emojiPixmap.isNull()) {
				if (!g.still) {
					const auto center = g.rect.center();
					p.translate(center);
					if (config.scale) {
						const auto sc = std::max(0.01, shown);
						p.scale(sc, sc);
					}
					if (config.rotate) {
						p.rotate(kRotateDegrees * (1. - shown));
					}
					p.translate(-center);
				}
				p.setOpacity(alpha);
				p.setRenderHint(QPainter::SmoothPixmapTransform, true);
				p.drawPixmap(g.rect, g.emojiPixmap, QRectF(g.emojiPixmap.rect()));
			}
			p.restore();
			continue;
		}

		const auto fade = Clamp01(shown * 1.15);
		if (!g.still) {
			if (slideDist != 0.) {
				p.translate(0., -slideDist * (1. - shown));
			}
			if (config.scale || config.rotate) {
				const auto pivot = QPointF(g.rect.center().x(), g.baseline - g.fontSize / 3.);
				p.translate(pivot);
				if (config.scale) {
					const auto sc = std::max(0.01, shown);
					p.scale(sc, sc);
				}
				if (config.rotate) {
					p.rotate(kRotateDegrees * (1. - shown));
				}
				p.translate(-pivot);
			}
		}

		auto sharpFade = fade;
		if (config.blur && shown < 1.) {
			const auto blurAlpha = std::min(1., (1. - shown) * 2.) * fade;
			if (blurAlpha > 0.015) {
				EnsureTextGlyphImage(g, dpr);
				if (!g.sharpImage.isNull()) {
					const auto &blurred = GetBlurredGlyphImage(g, shown, dpr);
					p.setRenderHint(QPainter::SmoothPixmapTransform, true);
					p.setOpacity(blurAlpha);
					p.drawImage(TextGlyphImageOrigin(g, dpr), blurred);
				}
			}
			sharpFade *= shown;
		}
		if (sharpFade > 0.004 && !g.text.isEmpty()) {
			p.setRenderHint(QPainter::TextAntialiasing, true);
			p.setOpacity(sharpFade);
			p.setFont(g.font);
			p.setPen(g.color);
			p.drawText(QPointF(g.rect.left(), g.baseline), g.text);
		}
		p.restore();
	}
}

// The text sliding into the place of the deleted one.
struct IncomingText {
	QRectF row;
	qreal from = 0.;
	qreal to = 0.;
	std::vector<QRectF> covered;
};

// Makes the deleted letters give way exactly under the incoming text.
[[nodiscard]] bool YieldToIncoming(
		GhostGlyph &cell,
		const IncomingText &incoming,
		const TextAnimationConfig &config,
		crl::time now) {
	const auto middle = cell.rect.center();
	const auto gap = incoming.from - incoming.to;
	if (gap > 1.
		&& middle.y() > incoming.row.top()
		&& middle.y() < incoming.row.bottom()
		&& middle.x() < incoming.from) {
		const auto reached = [&](qreal x) {
			const auto part = std::clamp((x - incoming.to) / gap, 0.03, 1.);
			return crl::time(std::lround(16.
				* config.durationMs / 300.
				* std::log(part) / std::log(1. - kFlowFollow)));
		};
		const auto start = reached(cell.rect.right());
		cell.wipeBack = true;
		cell.startTime = now + start;
		cell.wipeDuration = std::max(
			reached(cell.rect.left()) - start,
			crl::time(16));
		return true;
	}
	for (const auto &rect : incoming.covered) {
		if (rect.intersects(cell.rect)) {
			cell.startTime = now;
			cell.wipeDuration = GhostDuration(config) / 2;
			return true;
		}
	}
	return false;
}

void SpawnDeletionEffects(
		std::vector<GhostGlyph> &ghosts,
		ParticleSystem &particles,
		const TextAnimationConfig &config,
		std::vector<GhostGlyph> &&cells,
		const QRectF &particleBounds,
		const IncomingText &incoming,
		bool replaced,
		crl::time now) {
	if (cells.empty()) {
		return;
	}
	const auto scatter = config.particles;
	const auto falling = scatter && (config.particleStyle == int(ParticleStyle::Fall));
	const auto wide = !replaced
		&& !falling
		&& (int(cells.size()) >= kSweepFromChars);
	auto yielded = std::vector<bool>(cells.size(), false);
	auto yielding = false;
	if (wide) {
		for (auto i = 0; i != int(cells.size()); ++i) {
			yielded[i] = YieldToIncoming(cells[i], incoming, config, now);
			yielding = yielding || yielded[i];
		}
	}
	const auto sweep = wide && (scatter || yielding);

	if (sweep) {
		auto minX = cells[0].rect.left();
		auto maxX = cells[0].rect.right();
		for (const auto &c : cells) {
			minX = std::min(minX, c.rect.left());
			maxX = std::max(maxX, c.rect.right());
		}
		const auto span = std::max(qreal(1.), maxX - minX);
		// The rest must not outlive the text that already took its place.
		const auto total = std::min(
			kSweepMaxMs,
			kSweepBaseMs + crl::time(cells.size()) * kSweepStepMs)
			/ (yielding ? 2 : 1);
		for (auto i = 0; i != int(cells.size()); ++i) {
			auto &c = cells[i];
			c.still = true;
			if (yielded[i]) {
				continue;
			}
			const auto delay = crl::time(std::lround(
				float64(total) * (c.rect.left() - minX) / span));
			c.startTime = now + delay;
			c.wipeDuration = std::max(
				crl::time(1),
				crl::time(std::lround(
					float64(total) * std::max(qreal(1.), c.rect.width()) / span)));
		}
	} else {
		for (auto &c : cells) {
			c.startTime = now;
			c.wipeDuration = 0;
			c.still = replaced;
		}
	}

	if (scatter) {
		particles.burst(config, cells, particleBounds, now);
	}
	if ((config.ghosts || (scatter && sweep)) && !falling) {
		for (auto &c : cells) {
			if (int(ghosts.size()) >= kMaxGhosts) {
				break;
			}
			if (c.isEmoji && c.emojiPixmap.isNull()) {
				continue;
			}
			ghosts.push_back(std::move(c));
		}
	}
}

struct TextDiff {
	int pos = 0;
	int removed = 0;
	int added = 0;
};

[[nodiscard]] TextDiff ComputeTextDiff(
		const QString &oldText,
		const QString &newText) {
	const auto oldLen = int(oldText.size());
	const auto newLen = int(newText.size());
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

void DisambiguateEdit(
		const QString &oldText,
		const QString &newText,
		TextDiff &diff,
		int cursorPos,
		int insertionPosition = -1) {
	if ((diff.added > 0) == (diff.removed > 0)) {
		return;
	}
	const auto candidate = (diff.added && insertionPosition >= 0)
		? insertionPosition
		: cursorPos - diff.added;
	if (candidate < 0 || candidate >= diff.pos
		|| candidate + diff.removed > oldText.size()
		|| candidate + diff.added > newText.size()) {
		return;
	}
	const auto oldView = QStringView(oldText);
	const auto newView = QStringView(newText);
	if (oldView.left(candidate) == newView.left(candidate)
		&& oldView.mid(candidate + diff.removed) == newView.mid(candidate + diff.added)) {
		diff.pos = candidate;
	}
}

[[nodiscard]] bool NeedsNativeSelection(QStringView text) {
	// Logical neighbors can occupy disjoint visual runs. Let Qt paint the
	// selection for RTL content and explicit embeddings/isolates.
	for (auto i = qsizetype(0); i < text.size(); ++i) {
		const auto ch = text[i];
		const auto u = (ch.isHighSurrogate() && i + 1 < text.size() && text[i + 1].isLowSurrogate())
			? QChar::surrogateToUcs4(ch, text[++i])
			: char32_t(ch.unicode());
		switch (QChar::direction(u)) {
		case QChar::DirR:
		case QChar::DirAL:
		case QChar::DirAN:
		case QChar::DirRLE:
		case QChar::DirRLO:
		case QChar::DirLRE:
		case QChar::DirLRO:
		case QChar::DirLRI:
		case QChar::DirRLI:
		case QChar::DirFSI:
		case QChar::DirPDI:
		case QChar::DirPDF:
			return true;
		default:
			break;
		}
	}
	return false;
}

[[nodiscard]] bool NeedsNativeSelection(const QTextCursor &cursor) {
	if (!cursor.hasSelection()) {
		return false;
	}
	const auto end = cursor.selectionEnd();
	for (auto block = cursor.document()->findBlock(cursor.selectionStart());
			block.isValid() && block.position() < end; block = block.next()) {
		if (NeedsNativeSelection(block.text())) {
			return true;
		}
	}
	return false;
}

[[nodiscard]] qreal ApproachSelection(
		qreal value,
		qreal target,
		qreal follow,
		qreal crawl) {
	const auto delta = target - value;
	const auto step = std::max(std::abs(delta) * follow, crawl);
	if (std::abs(delta) <= std::max(step, qreal(kSelectionSettle))) {
		return target;
	}
	return value + ((delta > 0.) ? step : -step);
}

[[nodiscard]] QPainterPath BuildRoundedUnionPath(
		const std::vector<QRectF> &rects,
		qreal cornerRadius) {
	auto result = QPainterPath();
	if (rects.empty()) {
		return result;
	}
	if (rects.size() == 1) {
		const auto &rc = rects[0];
		const auto r = std::min({
			cornerRadius,
			rc.width() * 0.5,
			rc.height() * 0.5,
		});
		result.addRoundedRect(rc, r, r);
		return result;
	}
	auto raw = QPainterPath();
	raw.setFillRule(Qt::WindingFill);
	for (const auto &rc : rects) {
		raw.addRect(rc);
	}
	const auto polys = raw.simplified().toSubpathPolygons();
	for (const auto &poly : polys) {
		auto pts = std::vector<QPointF>();
		pts.reserve(poly.size());
		for (const auto &pt : poly) {
			if (!pts.empty()
				&& std::hypot(pt.x() - pts.back().x(), pt.y() - pts.back().y()) < 0.1) {
				continue;
			}
			pts.push_back(pt);
		}
		if (pts.size() >= 2
			&& std::hypot(pts.front().x() - pts.back().x(), pts.front().y() - pts.back().y()) < 0.1) {
			pts.pop_back();
		}
		const auto n0 = int(pts.size());
		if (n0 < 3) {
			continue;
		}
		auto clean = std::vector<QPointF>();
		clean.reserve(n0);
		for (auto i = 0; i < n0; ++i) {
			const auto &prev = pts[(i + n0 - 1) % n0];
			const auto &curr = pts[i];
			const auto &next = pts[(i + 1) % n0];
			const auto v1x = curr.x() - prev.x();
			const auto v1y = curr.y() - prev.y();
			const auto v2x = next.x() - curr.x();
			const auto v2y = next.y() - curr.y();
			if (std::abs(v1x * v2y - v1y * v2x) > 0.05) {
				clean.push_back(curr);
			}
		}
		const auto n = int(clean.size());
		if (n < 3) {
			continue;
		}
		auto started = false;
		for (auto i = 0; i < n; ++i) {
			const auto &prev = clean[(i + n - 1) % n];
			const auto &curr = clean[i];
			const auto &next = clean[(i + 1) % n];
			const auto d1x = prev.x() - curr.x();
			const auto d1y = prev.y() - curr.y();
			const auto d2x = next.x() - curr.x();
			const auto d2y = next.y() - curr.y();
			const auto l1 = std::hypot(d1x, d1y);
			const auto l2 = std::hypot(d2x, d2y);
			if (l1 < 0.01 || l2 < 0.01) {
				continue;
			}
			const auto r = std::min({ cornerRadius, l1 * 0.49, l2 * 0.49 });
			const auto entry = QPointF(
				curr.x() + d1x / l1 * r,
				curr.y() + d1y / l1 * r);
			const auto exit = QPointF(
				curr.x() + d2x / l2 * r,
				curr.y() + d2y / l2 * r);
			if (!started) {
				result.moveTo(entry);
				started = true;
			} else {
				result.lineTo(entry);
			}
			result.quadTo(curr, exit);
		}
		if (started) {
			result.closeSubpath();
		}
	}
	return result;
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
	const auto prev = int(finder.toPreviousBoundary());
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
	const auto next = int(finder.toNextBoundary());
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
		const TextAnimationConfig &config,
		bool hasParticles) {
	const auto pad = config.blur ? MaxBlurPadLogical() : 5;
	const auto slide = config.slide
		? int(std::ceil(style::ConvertScaleExact(kSlideDistanceDip)))
		: 0;
	const auto extraTransform = (config.scale || config.rotate) ? 8 : 2;
	auto result = OverflowMargins{
		.top = slide + pad + extraTransform,
		.bottom = std::max(pad, int(std::ceil(slide * 0.35))) + extraTransform,
		.left = pad + extraTransform,
		.right = pad + extraTransform,
	};
	if (hasParticles) {
		const auto scaleFactor = style::Scale() / 100.;
		result.top = std::max(result.top, int(std::ceil(90. * scaleFactor)));
		result.bottom = std::max(result.bottom, int(std::ceil(110. * scaleFactor)));
		result.left = std::max(result.left, int(std::ceil(90. * scaleFactor)));
		result.right = std::max(result.right, int(std::ceil(90. * scaleFactor)));
	}
	return result;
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
		int initialDeficit,
		bool requireFullBottom = false) {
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
			|| (!requireFullBottom
				&& best.host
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

	const auto cursorPos = std::clamp(edit->cursorPosition(), 0, int(text.size()));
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
		const auto selLen = int(edit->selectedText().size());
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

// Qt rounds pure translations even with SmoothPixmapTransform.
[[nodiscard]] const QImage &ShiftGlyphRows(const QImage &image, int weight) {
	if (!weight) {
		return image;
	}
	static auto scratch = QImage();
	if (scratch.size() != image.size() || scratch.format() != image.format()) {
		scratch = QImage(image.size(), image.format());
	}
	scratch.setDevicePixelRatio(image.devicePixelRatio());
	for (auto y = 0; y != image.height(); ++y) {
		const auto row = reinterpret_cast<const QRgb*>(image.constScanLine(y));
		const auto above = reinterpret_cast<const QRgb*>(
			image.constScanLine(std::max(0, y - 1)));
		auto out = reinterpret_cast<QRgb*>(scratch.scanLine(y));
		for (auto x = 0; x != image.width(); ++x) {
			out[x] = anim::unshifted(
				anim::shifted(row[x]) * (256 - weight)
				+ anim::shifted(above[x]) * weight);
		}
	}
	return scratch;
}

void PaintGlyphMotion(
		QPainter &p,
		AnimatingGlyph &g,
		const TextAnimationConfig &config,
		qreal dpr,
		float64 t,
		float64 eased,
		float64 shown,
		float64 opacity) {
	EnsureTextGlyphImage(g, dpr);
	if (g.sharpImage.isNull()) {
		return;
	}
	const auto transform = config.scale || config.rotate;
	const auto moving = config.slide || transform;
	auto weight = 0;
	p.save();
	if (config.slide) {
		const auto dy = style::ConvertScaleExact(kSlideDistanceDip)
			* (eased - 1.);
		const auto pixels = transform ? (dy * dpr) : std::floor(dy * dpr);
		weight = anim::interpolate(0, 256, dy * dpr - pixels);
		p.translate(0., pixels / dpr);
	}
	if (transform) {
		const auto pivot = QPointF(
			g.rect.center().x(),
			g.baseline - g.fontSize / 3.);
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

	const auto origin = TextGlyphImageOrigin(g, dpr);
	p.setRenderHint(QPainter::SmoothPixmapTransform);
	if (config.blur) {
		const auto blurAlpha = (1. - shown)
			* SmoothStep(3. * t)
			* opacity;
		if (blurAlpha > 0.004) {
			p.setOpacity(blurAlpha);
			const auto &blurred = GetBlurredGlyphImage(g, shown, dpr);
			p.drawImage(origin, ShiftGlyphRows(blurred, weight));
		}
	}

	if (moving) {
		p.setOpacity(shown * opacity);
		p.drawImage(origin, ShiftGlyphRows(g.sharpImage, weight));
	}
	p.restore();
}

void PaintAppearingGlyph(
		QPainter &p,
		AnimatingGlyph &g,
		const QRect &textClip,
		const TextAnimationConfig &config,
		qreal dpr,
		float64 t) {
	const auto shown = GlyphShown(config.easing, t);
	if (shown <= 0. || g.text.isEmpty()) {
		return;
	}
	const auto transform = config.scale || config.rotate;
	const auto moving = config.slide || transform;
	const auto eased = moving ? ApplyEasing(config.easing, t) : 1.;
	// Hand off to native ClearType text while blur still masks edge changes on
	// monotonic curves, and only after rebounds finish on spring/bounce curves.
	const auto settled = [&] {
		if (!moving) {
			return 1.;
		}
		switch (static_cast<TextAnimEasing>(config.easing)) {
		case TextAnimEasing::Linear:
			return SmoothStep((t - 0.78) / 0.22);
		case TextAnimEasing::Overshoot:
			return SmoothStep((t - 0.75) / 0.23);
		case TextAnimEasing::Elastic:
			return transform
				? SmoothStep((t - 0.55) / 0.35)
				: SmoothStep((t - 0.50) / 0.28);
		case TextAnimEasing::Bounce:
			return SmoothStep((t - 0.84) / 0.16);
		case TextAnimEasing::Soft:
		case TextAnimEasing::Smooth:
		default:
			return transform
				? SmoothStep((t - 0.50) / 0.40)
				: SmoothStep((t - 0.25) / 0.45);
		}
	}();
	const auto motion = moving
		? (1. - settled * settled)
		: (config.blur ? 1. : 0.);
	if (motion > 0.) {
		PaintGlyphMotion(p, g, config, dpr, t, eased, shown, motion);
	}
	if (settled > 0.) {
		// Keep painter opacity at one so Qt uses native subpixel text throughout.
		const auto alpha = g.color.alphaF() * shown * settled;
		p.save();
		p.setClipRect(textClip, Qt::IntersectClip);
		p.setFont(g.font);
		p.setPen(WithAlphaF(g.color, alpha));
		p.drawText(QPointF(g.rect.left(), g.baseline), g.text);
		p.restore();
	}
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
	for (auto &g : glyphs) {
		if (g.rect.isEmpty()
			|| g.text.isEmpty()
			|| g.rect.right() <= metrics.contentRect.left()
			|| g.rect.left() >= metrics.contentRect.left() + metrics.contentRect.width()) {
			continue;
		}
		if (now < g.startTime) {
			continue;
		}
		const auto t = Clamp01(float64(now - g.startTime) / float64(duration));
		PaintAppearingGlyph(p, g, metrics.contentRect, config, dpr, t);
	}
}

[[nodiscard]] crl::time CombineDelays(crl::time a, crl::time b) {
	if (a == 0 || b == 0) {
		return 0;
	}
	if (a < 0) {
		return b;
	}
	if (b < 0) {
		return a;
	}
	return std::min(a, b);
}

[[nodiscard]] crl::time RemainingWakeDelay(
		crl::time delay,
		crl::time nextTime,
		crl::time now) {
	if (delay > 0 && nextTime > now) {
		return nextTime - now;
	}
	return delay;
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

float64 TextAnimationEase(int easing, float64 progress) {
	return ApplyEasing(easing, progress);
}

QColor TextCaretRainbowColor(const QColor &base, float64 hue) {
	return RainbowColor(base, crl::time(Clamp01(hue) * (kRainbowPeriodMs - 1)));
}

void PaintParticleSample(
		QPainter &p,
		int style,
		const QRectF &rect,
		const QFont &font,
		const QColor &color) {
	struct Item {
		qreal x = 0.;
		qreal y = 0.;
		qreal size = 0.;
		qreal rotation = 0.;
		int shape = 0;
		float64 alpha = 1.;
	};
	const auto items = [&]() -> std::vector<Item> {
		switch (static_cast<ParticleStyle>(style)) {
		case ParticleStyle::Snow:
			return {
				{ 0.34, 0.45, 0.56, 8., kSnowFern },
				{ 0.70, 0.66, 0.40, 20., kSnowPlate },
				{ 0.66, 0.22, 0.24, 0., kSnowStar, 0.8 },
				{ 0.14, 0.20, 0.09, 0., kSnowPowder, 0.7 },
				{ 0.48, 0.88, 0.10, 0., kSnowPowder, 0.8 },
				{ 0.90, 0.36, 0.09, 0., kSnowPowder, 0.6 },
				{ 0.12, 0.80, 0.08, 0., kSnowPowder, 0.6 },
			};
		case ParticleStyle::Sakura:
			return {
				{ 0.36, 0.44, 0.66, 10., kSakuraFlower },
				{ 0.74, 0.27, 0.32, 60., kSakuraPetal },
				{ 0.72, 0.74, 0.40, -35., kSakuraPetal },
				{ 0.22, 0.88, 0.24, 110., kSakuraPetal, 0.8 },
			};
		case ParticleStyle::Letters:
			return {
				{ 0.20, 0.62, 0.40, -14., 0 },
				{ 0.46, 0.34, 0.30, 24., 1, 0.8 },
				{ 0.62, 0.72, 0.34, -32., 2, 0.7 },
				{ 0.80, 0.34, 0.24, 40., 0, 0.45 },
				{ 0.92, 0.66, 0.18, 12., 1, 0.3 },
			};
		case ParticleStyle::Fall:
			return {
				{ 0.18, 0.80, 0.42, 74., 0 },
				{ 0.44, 0.82, 0.42, -28., 1 },
				{ 0.66, 0.30, 0.42, 22., 2 },
				{ 0.84, 0.78, 0.42, 158., 0 },
			};
		case ParticleStyle::Dust:
		default: {
			auto result = std::vector<Item>();
			auto rng = std::mt19937(21);
			auto roll = std::uniform_real_distribution<qreal>(0., 1.);
			for (auto i = 0; i < 26; ++i) {
				const auto x = std::pow(roll(rng), 1.3);
				result.push_back({
					.x = 0.04 + 0.92 * x,
					.y = 0.5 + (roll(rng) - 0.5) * (0.35 + 0.6 * x),
					.size = 0.07 + 0.09 * roll(rng),
					.alpha = 1. - 0.65 * x,
				});
			}
			return result;
		}
		}
	}();
	static const auto kLetters = QStringLiteral("aek");
	p.save();
	auto hq = PainterHighQualityEnabler(p);
	for (const auto &item : items) {
		auto pt = DeletionParticle();
		pt.style = style;
		pt.shape = item.shape;
		pt.x = rect.left() + item.x * rect.width();
		pt.y = rect.top() + item.y * rect.height();
		pt.size = item.size * rect.height();
		pt.rotation = item.rotation;
		pt.time = 100.;
		pt.shade = 0.3;
		pt.color = color;
		pt.font = font;
		pt.text = kLetters.mid(item.shape % int(kLetters.size()), 1);
		PaintParticle(p, pt, item.alpha);
	}
	p.restore();
}

ParticleSystem::ParticleSystem() = default;

void ParticleSystem::clear() {
	ReleaseVector(_items);
	_lastStepTime = 0;
}

qreal ParticleSystem::rand01() {
	thread_local auto rng = std::mt19937(std::random_device{}());
	return std::uniform_real_distribution<qreal>(0., 1.)(rng);
}

qreal ParticleSystem::randRange(qreal minVal, qreal maxVal) {
	return minVal + rand01() * (maxVal - minVal);
}

void ParticleSystem::burst(
		const TextAnimationConfig &config,
		const std::vector<GhostGlyph> &cells,
		const QRectF &bounds,
		crl::time now) {
	if (cells.empty() || int(_items.size()) >= kMaxParticles) {
		return;
	}
	if (_items.empty()) {
		_lastStepTime = now;
	}
	const auto scaleFactor = style::Scale() / 100.;
	const auto vScale = kParticleVelocityScale * scaleFactor;
	const auto sweep = (cells[0].wipeDuration > 0);
	const auto room = kMaxParticles - int(_items.size());
	const auto canSampleOutline = (int(cells.size()) <= kMaxOutlineSampleCells);

	auto sampledPts = std::vector<QPointF>();
	sampledPts.reserve(24);

	for (const auto &cell : cells) {
		if (int(_items.size()) >= kMaxParticles) {
			break;
		}
		auto effectiveStyle = config.particleStyle;
		const auto unusableForText = cell.isEmoji
			|| cell.text.isEmpty()
			|| cell.text.contains(QChar::ObjectReplacementCharacter);
		if (unusableForText
			&& (effectiveStyle == int(ParticleStyle::Letters)
				|| effectiveStyle == int(ParticleStyle::Fall))) {
			effectiveStyle = int(ParticleStyle::Dust);
		}
		const auto isFall = (effectiveStyle == int(ParticleStyle::Fall));
		const auto base = std::max(qreal(1.), cell.fontSize);
		const auto mix = ComputeParticleMix(
			effectiveStyle,
			config.particleAmount,
			sweep);
		const auto fit = std::min(
			1.,
			room / ((mix.main + mix.fine) * qreal(cells.size())));
		const auto roll = [&](qreal count) {
			return int(std::floor(count * fit + rand01()));
		};
		const auto mainCount = isFall
			? 1
			: std::max(roll(mix.main), sweep ? 0 : 1);
		const auto budget = std::min(
			mainCount + (isFall ? 0 : roll(mix.fine)),
			kMaxParticles - int(_items.size()));
		const auto width = std::max(qreal(1.), cell.rect.width());
		const auto top = cell.baseline - base * 0.78;
		const auto height = std::max(qreal(1.), base * 0.82);
		const auto cx = cell.rect.left() + width * 0.5;
		const auto cy = top + height * 0.55;

		sampledPts.clear();
		if (!isFall && !unusableForText && canSampleOutline) {
			auto outline = QPainterPath();
			outline.addText(QPointF(cell.rect.left(), cell.baseline), cell.font, cell.text);
			if (!outline.isEmpty()) {
				if (sweep) {
					const auto ob = outline.boundingRect();
					if (ob.width() > 0.5 && ob.height() > 0.5) {
						const auto maxTries = budget * 8;
						for (auto t = 0; int(sampledPts.size()) < budget && t < maxTries; ++t) {
							const auto pt = QPointF(
								ob.left() + rand01() * ob.width(),
								ob.top() + rand01() * ob.height());
							if (outline.contains(pt)) {
								sampledPts.push_back(pt);
							}
						}
					}
				} else {
					for (auto j = 0; j < budget; ++j) {
						sampledPts.push_back(outline.pointAtPercent(rand01()));
					}
				}
			}
		}

		for (auto j = 0; j < budget; ++j) {
			auto px = qreal(0.);
			auto py = qreal(0.);
			if (isFall) {
				px = cx;
				py = cell.baseline - base * 0.35;
			} else if (j < int(sampledPts.size())) {
				px = sampledPts[j].x();
				py = sampledPts[j].y();
			} else {
				px = cell.rect.left()
					+ width * (j + 0.5) / qreal(budget)
					+ (rand01() - 0.5) * width * 0.6;
				py = top + rand01() * height;
			}

			auto pt = DeletionParticle();
			pt.style = effectiveStyle;
			pt.x = px;
			pt.y = py;
			pt.color = cell.color;
			pt.text = cell.text;
			pt.font = cell.font;
			pt.life = 1.;
			pt.time = 0.;
			pt.rotation = rand01() * 360.;
			pt.flicker = 0.;
			pt.flickerPhase = rand01() * kTwoPi;
			pt.wobblePhase = rand01() * kTwoPi;
			pt.turbulencePx = rand01() * kTwoPi;
			pt.turbulencePy = rand01() * kTwoPi;

			switch (static_cast<ParticleStyle>(effectiveStyle)) {
			case ParticleStyle::Snow: {
				const auto roll = rand01();
				const auto near = (j < mainCount) && (roll < 0.45);
				pt.shape = (j >= mainCount)
					? kSnowPowder
					: !near
					? kSnowStar
					: (roll < 0.25)
					? kSnowFern
					: kSnowPlate;
				pt.size = (pt.shape == kSnowPowder)
					? std::max(1.3 * scaleFactor, base * randRange(0.10, 0.21))
					: near
					? base * randRange(0.72, 0.98)
					: base * randRange(0.42, 0.62);
				// Near flakes fall faster, which gives the flurry some depth.
				pt.terminal = scaleFactor * ((pt.shape == kSnowPowder)
					? randRange(0.16, 0.34)
					: near
					? randRange(0.52, 0.74)
					: randRange(0.34, 0.50));
				pt.vx = randRange(-0.9, 0.9) * scaleFactor;
				pt.vy = -randRange(0.15, 1.35) * scaleFactor;
				pt.wobble = randRange(0.20, 0.55) * scaleFactor;
				pt.wobbleSpeed = randRange(0.030, 0.055);
				pt.spin = randRange(-1.5, 1.5);
				pt.flip = rand01() * kTwoPi;
				pt.flipSpeed = randRange(0.020, 0.050);
				pt.shade = rand01();
				pt.decay = (pt.shape == kSnowPowder)
					? randRange(0.011, 0.018)
					: randRange(0.0080, 0.0125);
				break;
			}
			case ParticleStyle::Sakura:
				pt.shape = (j >= mainCount)
					? kSakuraFlake
					: (rand01() < 0.14)
					? kSakuraFlower
					: kSakuraPetal;
				pt.size = base * ((pt.shape == kSakuraFlake)
					? randRange(0.26, 0.40)
					: (pt.shape == kSakuraFlower)
					? randRange(1.05, 1.30)
					: randRange(0.56, 0.92));
				pt.terminal = scaleFactor * ((pt.shape == kSakuraFlake)
					? randRange(0.32, 0.48)
					: randRange(0.46, 0.68));
				pt.vx = randRange(-0.7, 1.1) * scaleFactor;
				pt.vy = -randRange(0.25, 1.45) * scaleFactor;
				pt.wobble = randRange(0.55, 1.10) * scaleFactor;
				pt.wobbleSpeed = randRange(0.040, 0.062);
				pt.spin = randRange(-0.9, 0.9);
				pt.flip = rand01() * kTwoPi;
				pt.flipSpeed = randRange(0.035, 0.075);
				pt.shade = rand01();
				pt.decay = randRange(0.0070, 0.0115);
				break;
			case ParticleStyle::Letters: {
				const auto angle = -kPi * 0.5 + randRange(-1.1, 1.1);
				const auto force = randRange(1.6, 3.8);
				pt.vx = std::cos(angle) * force * kParticleSpreadX * vScale;
				pt.vy = std::sin(angle) * force * kParticleSpreadY * vScale;
				pt.size = std::max(5.0 * scaleFactor, base * randRange(0.38, 0.86));
				pt.decay = randRange(0.014, 0.028);
				pt.gravity = 0.09 * vScale;
				pt.drag = 0.015;
				pt.wind = randRange(-0.010, 0.010) * vScale;
				pt.spin = randRange(-14.0, 14.0);
				pt.spinDamping = 0.992;
				pt.turbulence = 0.008 * vScale;
				pt.turbulenceFx = randRange(0.08, 0.16);
				pt.turbulenceFy = randRange(0.07, 0.14);
				break;
			}
			case ParticleStyle::Fall:
				pt.vx = randRange(-0.05, 0.05) * base * 1.4;
				pt.vy = -randRange(0.09, 0.18) * base;
				pt.size = std::max(6.0 * scaleFactor, base);
				pt.decay = randRange(0.0045, 0.0065);
				pt.gravity = base * 0.011;
				pt.drag = 0.012;
				pt.rotation = 0.;
				pt.spin = randRange(-5.0, 5.0);
				pt.spinDamping = 0.995;
				pt.restitution = randRange(0.35, 0.50);
				pt.bounded = true;
				pt.minX = bounds.left();
				pt.maxX = bounds.right();
				pt.maxY = bounds.bottom() - scaleFactor;
				break;
			case ParticleStyle::Dust:
			default: {
				const auto angle = rand01() * kTwoPi;
				const auto force = randRange(0.6, 2.6);
				pt.vx = std::cos(angle) * force * kParticleSpreadX * vScale;
				pt.vy = (std::sin(angle) * force * kParticleSpreadY * 0.6
					- randRange(0.5, 1.3)) * vScale;
				pt.size = std::max(1.8 * scaleFactor, randRange(base * 0.14, base * 0.28));
				pt.decay = randRange(0.014, 0.032);
				pt.gravity = 0.012 * vScale;
				pt.drag = 0.050;
				pt.wind = randRange(-0.010, 0.010) * vScale;
				pt.turbulence = 0.055 * vScale;
				pt.turbulenceFx = randRange(0.11, 0.23);
				pt.turbulenceFy = randRange(0.09, 0.19);
				pt.flicker = randRange(0.25, 0.50);
				pt.spin = randRange(-4.0, 4.0);
				break;
			}
			}

			const auto airborne = (effectiveStyle == int(ParticleStyle::Snow))
				|| (effectiveStyle == int(ParticleStyle::Sakura));
			if (!isFall) {
				if (sweep && airborne) {
					pt.vx += randRange(0.2, 0.9) * scaleFactor;
				} else if (sweep) {
					pt.vx = std::abs(pt.vx) * 0.35 + randRange(0.5, 1.8) * vScale;
					pt.vy = std::min(pt.vy, qreal(0.)) * 0.4 - randRange(0.3, 1.1) * vScale;
					pt.wind = std::abs(pt.wind) + randRange(0.004, 0.012) * vScale;
					if (effectiveStyle == int(ParticleStyle::Dust)) {
						pt.gravity = -randRange(0.002, 0.008) * vScale;
						pt.decay *= 0.7;
						pt.size *= randRange(0.6, 1.0);
					}
				}
				if (sweep) {
					const auto across = Clamp01((px - cell.rect.left()) / width);
					const auto reach = cell.wipeBack ? (1. - across) : across;
					const auto cellDelay = std::max(crl::time(0), cell.startTime - now);
					pt.wait = (float64(cellDelay) + float64(cell.wipeDuration) * reach) / 16.
						+ randRange(0., 1.5);
				} else {
					pt.vx += ((px - cx) / std::max(qreal(1.), width * 0.5)) * 1.5 * vScale;
					pt.vy += ((py - cy) / std::max(qreal(1.), height * 0.5)) * 0.5 * vScale;
				}
			}

			_items.push_back(std::move(pt));
		}
	}
}

void ParticleSystem::stepAirborne(
		DeletionParticle &pt,
		float64 scale,
		crl::time now) {
	// Air drag pulls the launch impulse towards a slow swaying fall, while
	// one gust field moves the neighbours together.
	const auto scaleFactor = style::Scale() / 100.;
	const auto petal = (pt.style == int(ParticleStyle::Sakura));
	const auto gust = std::sin(
		float64(now % 1000000) * 0.0013 + pt.x * 0.011 / scaleFactor)
		* 0.30 * scaleFactor;
	const auto sway = std::sin(pt.wobblePhase);
	const auto glide = petal
		? (1. - 0.55 * std::cos(pt.wobblePhase * 2.))
		: 1.;
	const auto settle = 1. - std::pow(petal ? 0.935 : 0.95, scale);
	pt.vx += (gust + sway * pt.wobble - pt.vx) * settle;
	pt.vy += (pt.terminal * glide - pt.vy) * settle;
	pt.x += pt.vx * scale;
	pt.y += pt.vy * scale;
	pt.rotation += pt.spin * scale;
	if (petal) {
		// A petal leans into the direction it glides to.
		pt.rotation += std::cos(pt.wobblePhase) * pt.wobbleSpeed * 34. * scale;
	}
	pt.flip += pt.flipSpeed
		* (1. + std::abs(pt.vy) / scaleFactor * 0.6)
		* scale;
	pt.life -= pt.decay * scale;
}

bool ParticleSystem::step(crl::time now) {
	if (_items.empty()) {
		_lastStepTime = 0;
		return false;
	}
	if (_lastStepTime == 0) {
		_lastStepTime = now;
		return true;
	}
	const auto elapsed = now - _lastStepTime;
	if (elapsed <= 0) {
		return !_items.empty();
	}
	_lastStepTime = now;
	const auto scale = std::clamp(float64(elapsed) / 16., 0.25, 3.0);

	for (auto i = int(_items.size()) - 1; i >= 0; --i) {
		auto &pt = _items[i];
		if (pt.wait > 0.) {
			pt.wait -= scale;
			continue;
		}
		pt.time += scale;
		pt.wobblePhase += pt.wobbleSpeed * scale;
		if (pt.style == int(ParticleStyle::Snow)
			|| pt.style == int(ParticleStyle::Sakura)) {
			stepAirborne(pt, scale, now);
			if (pt.life <= 0.) {
				_items[i] = std::move(_items.back());
				_items.pop_back();
			}
			continue;
		}
		pt.vx += pt.wind * scale;
		if (pt.turbulence != 0.) {
			pt.vx += std::sin(pt.time * pt.turbulenceFx + pt.turbulencePx)
				* pt.turbulence * scale;
			pt.vy += std::cos(pt.time * pt.turbulenceFy + pt.turbulencePy)
				* pt.turbulence * 0.6 * scale;
		}
		const auto sway = (pt.wobble == 0.)
			? 0.
			: (std::sin(pt.wobblePhase) * pt.wobble);
		pt.x += (pt.vx + sway) * scale;
		pt.y += pt.vy * scale;
		pt.vy += pt.gravity * scale;
		const auto damping = std::pow(1. - std::min(0.5, pt.drag), scale);
		pt.vx *= damping;
		pt.vy *= 1. - (1. - damping) * 0.55;
		pt.rotation += pt.spin * scale;
		if (pt.spinDamping < 1.) {
			pt.spin *= std::pow(pt.spinDamping, scale);
		}
		if (pt.bounded && pt.maxX > pt.minX) {
			const auto half = pt.size * 0.32;
			if (pt.x - half < pt.minX) {
				pt.x = pt.minX + half;
				if (pt.vx < 0.) {
					pt.vx = -pt.vx * pt.restitution;
				}
			} else if (pt.x + half > pt.maxX) {
				pt.x = pt.maxX - half;
				if (pt.vx > 0.) {
					pt.vx = -pt.vx * pt.restitution;
				}
			}
			if (pt.y + half > pt.maxY) {
				pt.y = pt.maxY - half;
				if (pt.vy > 0.) {
					pt.vy = (pt.vy < pt.gravity * 2.5)
						? 0.
						: (-pt.vy * pt.restitution);
				}
				pt.vx *= std::pow(0.965, scale);
				const auto roll = qRadiansToDegrees(pt.vx / std::max(qreal(1.), half));
				pt.spin += (roll - pt.spin) * std::min(1., 0.25 * scale);
			}
		}
		pt.life -= pt.decay * scale;
		if (pt.life <= 0.) {
			_items[i] = std::move(_items.back());
			_items.pop_back();
		}
	}
	if (_items.empty()) {
		ReleaseVector(_items);
		_lastStepTime = 0;
	}
	return !_items.empty();
}

void ParticleSystem::paint(QPainter &p) const {
	if (_items.empty()) {
		return;
	}
	p.save();
	auto hq = PainterHighQualityEnabler(p);
	for (const auto &pt : _items) {
		const auto fall = (pt.style == int(ParticleStyle::Fall));
		auto alpha = 0.;
		if (pt.wait > 0.) {
			alpha = fall ? 1. : 0.;
		} else if (fall) {
			alpha = std::min(1., Clamp01(pt.life) / 0.2);
		} else if (pt.style == int(ParticleStyle::Snow)
			|| pt.style == int(ParticleStyle::Sakura)) {
			alpha = SmoothStep(pt.life / 0.55) * Clamp01(pt.time / 4.);
		} else {
			alpha = SmoothStep(pt.life);
		}
		if (alpha > 0.004) {
			PaintParticle(p, pt, alpha);
		}
	}
	p.restore();
}

QRect ParticleSystem::computeDirtyRect(const QPoint &originInOverlay) const {
	if (_items.empty()) {
		return QRect();
	}
	auto unionRect = QRectF();
	for (const auto &pt : _items) {
		if (pt.wait > 0. && pt.style != int(ParticleStyle::Fall)) {
			continue;
		}
		auto r = qreal(0.);
		switch (static_cast<ParticleStyle>(pt.style)) {
		case ParticleStyle::Snow:
		case ParticleStyle::Sakura:
			r = pt.size + 3.;
			break;
		case ParticleStyle::Letters:
		case ParticleStyle::Fall:
			r = pt.size * 1.1 + 5.;
			break;
		case ParticleStyle::Dust:
		default:
			r = pt.size * 2.2 + 3.;
			break;
		}
		const auto pr = QRectF(pt.x - r, pt.y - r, r * 2., r * 2.);
		unionRect = unionRect.isEmpty() ? pr : unionRect.united(pr);
	}
	if (unionRect.isEmpty()) {
		return QRect();
	}
	return unionRect.translated(originInOverlay).toAlignedRect();
}

void SmoothCaret::reset() {
	_x = std::numeric_limits<qreal>::quiet_NaN();
	_y = 0.;
	_cellWidth = std::numeric_limits<qreal>::quiet_NaN();
	_targetHeight = 0.;
	_motion = 0.;
	_boost = 0.;
	_jumpFromPos = QPointF();
	_hasJumpFrom = false;
	_lastFrame = 0;
	_anchor = 0;
	_jumpTime = 0;
	_diveTime = 0;
	_pulseTime = 0;
	_stretchTime = 0;
	_lastTargetKey = -1;
	_lastOffset = -1;
	_focused = false;
	_shape = {};
	_trailHead = 0;
	_trailSize = 0;
}

void SmoothCaret::wake(crl::time now) {
	_anchor = now;
}

void SmoothCaret::shiftBy(const QPointF &delta) {
	if (!std::isnan(_x)) {
		_x += delta.x();
		_y += delta.y();
	}
	if (_hasJumpFrom) {
		_jumpFromPos += delta;
	}
	for (auto k = 0; k < _trailSize; ++k) {
		const auto i = (_trailHead + kTrailCapacity - 1 - k) % kTrailCapacity;
		_trail[i].rect.translate(delta);
	}
}

void SmoothCaret::onTyped(const QString &text, int from, int till, crl::time now) {
	auto jumped = false;
	auto dived = false;
	const auto end = std::min(till, int(text.size()));
	for (auto i = std::max(0, from); i < end && !(jumped && dived); ++i) {
		const auto ch = text.at(i);
		if (ch == u' ' && !jumped) {
			_jumpTime = now;
			_hasJumpFrom = !std::isnan(_x);
			if (_hasJumpFrom) {
				_jumpFromPos = QPointF(_x, _y);
			}
			jumped = true;
		} else if ((ch == u'\n' || ch == QChar::ParagraphSeparator) && !dived) {
			_diveTime = now;
			dived = true;
		}
	}
}

void SmoothCaret::onErased(crl::time now) {
	_pulseTime = now;
}

void SmoothCaret::rememberTrail(
		const QRectF &rect,
		qreal radius,
		const QColor &color,
		crl::time now) {
	const auto last = (_trailHead + kTrailCapacity - 1) % kTrailCapacity;
	if (_trailSize > 0 && now - _trail[last].time < kTrailSampleIntervalMs) {
		return;
	}
	_trail[_trailHead] = {
		.rect = rect,
		.radius = radius,
		.time = now,
		.color = color,
	};
	_trailHead = (_trailHead + 1) % kTrailCapacity;
	_trailSize = std::min(kTrailCapacity, _trailSize + 1);
}

bool SmoothCaret::pruneTrail(crl::time now) {
	auto alive = 0;
	while (alive < _trailSize) {
		const auto i = (_trailHead + kTrailCapacity - 1 - alive) % kTrailCapacity;
		if (now - _trail[i].time >= kTrailDurationMs) {
			break;
		}
		++alive;
	}
	_trailSize = alive;
	return (alive > 0);
}

void SmoothCaret::drawTrail(QPainter &p, crl::time now) const {
	p.save();
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);
	for (auto k = 0; k < _trailSize; ++k) {
		const auto i = (_trailHead + kTrailCapacity - 1 - k) % kTrailCapacity;
		const auto age = now - _trail[i].time;
		if (age >= kTrailDurationMs) {
			break;
		}
		const auto fade = 1. - float64(age) / float64(kTrailDurationMs);
		const auto alpha = fade * fade * kTrailAlpha * _trail[i].color.alphaF();
		if (alpha <= 0.004) {
			continue;
		}
		const auto shrink = 1. - (1. - fade) * 0.35;
		const auto &src = _trail[i].rect;
		const auto cx = src.center().x();
		const auto cy = src.center().y();
		const auto hw = src.width() * 0.5 * shrink;
		const auto hh = src.height() * 0.5 * shrink;
		const auto r = _trail[i].radius * shrink;
		p.setBrush(WithAlphaF(_trail[i].color, alpha));
		p.drawRoundedRect(QRectF(cx - hw, cy - hh, hw * 2., hh * 2.), r, r);
	}
	p.restore();
}

void SmoothCaret::drawShape(QPainter &p) const {
	p.save();
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);
	p.setBrush(_shape.color);
	p.drawRoundedRect(_shape.rect, _shape.radius, _shape.radius);
	p.restore();
}

void SmoothCaret::paintUnder(QPainter &p, crl::time now) const {
	if (_trailSize > 0) {
		drawTrail(p, now);
	}
	if (_shape.visible && _shape.wide) {
		drawShape(p);
	}
}

void SmoothCaret::paintOver(QPainter &p) const {
	if (_shape.visible && !_shape.wide) {
		drawShape(p);
	}
}

void SmoothCaret::expireWaves(crl::time now, crl::time jumpDuration) {
	if (_jumpTime != 0 && now - _jumpTime >= jumpDuration) {
		_jumpTime = 0;
		_hasJumpFrom = false;
	}
	if (_diveTime != 0 && now - _diveTime >= kDiveMs) {
		_diveTime = 0;
	}
	if (_pulseTime != 0 && now - _pulseTime >= kPulseMs) {
		_pulseTime = 0;
	}
	if (_stretchTime != 0 && now - _stretchTime >= kStretchMs) {
		_stretchTime = 0;
		_boost = 0.;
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

crl::time SmoothCaret::advance(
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
		crl::time now) {
	if (!active || targetRect.height() <= 0.) {
		if (_focused) {
			reset();
		}
		_shape = {};
		return -1;
	}

	if (!_focused) {
		_focused = true;
		_anchor = now;
	}

	if (cursorOffset != _lastOffset) {
		if (_lastOffset >= 0) {
			const auto delta = std::abs(cursorOffset - _lastOffset);
			if (delta > 2) {
				_boost = std::min(1., float64(delta) / 18.);
				_stretchTime = now;
			}
		}
		_lastOffset = cursorOffset;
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

	const auto signedDx = targetX - _x;
	const auto signedDy = targetY - _y;
	const auto distance = std::hypot(signedDx, signedDy);
	_motion += (distance - _motion) * std::min(1., 0.32 * dtMs / 16.);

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

	const auto scaleFactor = style::Scale() / 100.;
	const auto baseWidth = (shape == CaretShape::Thin)
		? std::max(1.0, 1.2 * scaleFactor)
		: (shape == CaretShape::Bold)
		? std::max(2.5, 3.5 * scaleFactor)
		: std::max(1.5, 2.0 * scaleFactor);
	const auto reach = kStretchDip * scaleFactor;
	const auto side = isRtl ? -1. : 1.;

	auto vx = _x;
	auto vy = _y;
	auto jump = 0.;
	auto dive = 0.;
	auto pulse = 0.;
	auto lunge = 0.;
	const auto hop = config.cursorLiquid
		&& (shape == CaretShape::Underline)
		&& (_jumpTime != 0)
		&& _hasJumpFrom
		&& (std::abs(_jumpFromPos.y() - targetY) < _targetHeight * 0.5);
	if (config.cursorLiquid) {
		jump = (!hop && _hasJumpFrom) ? WaveEasing(_jumpTime, kJumpMs, now) : 0.;
		dive = WaveEasing(_diveTime, kDiveMs, now);
		pulse = WaveEasing(_pulseTime, kPulseMs, now);
		lunge = WaveEasing(_stretchTime, kStretchMs, now) * _boost;
		if (jump > 0.) {
			const auto jumpBottom = _jumpFromPos.y() + _targetHeight * 0.5;
			vx += (_jumpFromPos.x() - vx) * jump;
			vy += (jumpBottom - _targetHeight * 0.08 - vy) * jump;
		}
		vy += _targetHeight * 0.28 * dive;
	}

	const auto travel = config.cursorLiquid
		? std::min(1., _motion / std::max(baseWidth, reach))
		: 0.;
	const auto stretch = config.cursorLiquid
		? std::min(
			reach * (1. + lunge * 0.70),
			_motion * (0.46 + lunge * 0.28)
				+ baseWidth * (1.4 * jump + 1.8 * lunge))
		: 0.;
	const auto baseW = isCellShape ? std::max(qreal(4.), _cellWidth) : baseWidth;
	const auto w = baseW * std::max(
		0.55,
		1. + travel * 0.22 + jump * 0.28 + dive * 0.10 + lunge * 0.14 - pulse * 0.34);
	const auto cx = isCellShape ? (vx + side * w * 0.5) : vx;
	const auto direction = (std::abs(signedDx) > 0.1)
		? ((signedDx > 0.) ? 1. : -1.)
		: ((targetX >= vx) ? 1. : -1.);
	auto l = cx - w * 0.5 - ((direction < 0.) ? stretch : 0.);
	auto r = cx + w * 0.5 + ((direction >= 0.) ? stretch : 0.);

	const auto currentTop = _y - _targetHeight * 0.5;
	const auto currentBottom = _y + _targetHeight * 0.5;
	const auto inset = _targetHeight
		* (0.06 + travel * 0.18 + jump * 0.10 + dive * 0.08 + pulse * 0.14);
	const auto shift = (vy - targetY) * 0.12;
	auto t = qreal(0.);
	auto b = qreal(0.);
	auto radius = qreal(0.);
	auto shapeAlpha = 1.;

	if (shape == CaretShape::Underline) {
		const auto h = std::max(1.8, 2.0 * scaleFactor);
		b = currentBottom - _targetHeight * 0.06 + shift;
		t = b - h;
		radius = h * 0.5;
	} else {
		t = currentTop + inset + shift;
		b = currentBottom - inset + shift;
		if (b - t < 2.) {
			const auto mid = (t + b) * 0.5;
			t = mid - 1.;
			b = mid + 1.;
		}
		if (shape == CaretShape::Block) {
			radius = std::min(r - l, b - t) * 0.18;
			shapeAlpha = kBlockCaretAlpha;
		} else {
			if (clipMaxX > clipMinX) {
				if (!config.cursorLiquid) {
					const auto clampedL = std::clamp(
						l,
						clipMinX,
						std::max(clipMinX, clipMaxX - w));
					r = clampedL + (r - l);
					l = clampedL;
				} else {
					l = std::clamp(l, clipMinX, std::max(clipMinX, clipMaxX - baseWidth));
					r = std::clamp(r, l + baseWidth, std::max(l + baseWidth, clipMaxX));
				}
			}
			radius = std::min(r - l, b - t) * 0.5;
		}
	}

	if (hop) {
		const auto pHop = Clamp01(float64(now - _jumpTime) / float64(kHopMs));
		const auto cellW = std::max(qreal(4.), _cellWidth);
		const auto gap = std::min(std::abs(targetX - _jumpFromPos.x()), cellW * 3.);
		const auto pulled = cellW * (1. - kHopSquash);
		auto back = qreal(0.);
		auto front = qreal(0.);
		if (pHop < kHopGather) {
			back = -gap + pulled * SmoothStep(pHop / kHopGather);
			front = cellW - gap;
		} else {
			const auto q = (pHop - kHopGather) / (1. - kHopGather);
			const auto settle = SpringEasing(q);
			back = (pulled - gap) * (1. - settle);
			front = cellW - gap + gap * settle;
		}
		const auto baseH = std::max(1.8, 2.0 * scaleFactor);
		const auto stroke = baseH * std::clamp(
			std::sqrt(cellW / std::max(qreal(1.), front - back)),
			0.7,
			1.9);
		l = std::min(targetX + side * back, targetX + side * front);
		r = std::max(targetX + side * back, targetX + side * front);
		b = currentBottom - _targetHeight * 0.06 + (stroke - baseH) * 0.5;
		t = b - stroke;
		radius = stroke * 0.5;
	} else if (jump > 0.) {
		const auto ball = std::max(baseWidth * 2.7, _targetHeight * 0.36);
		l += (cx - ball * 0.5 - l) * jump;
		r += (cx + ball * 0.5 - r) * jump;
		t += (vy - ball - t) * jump;
		b += (vy - b) * jump;
		radius += (ball * 0.5 - radius) * jump;
	}

	const auto rect = QRectF(l, t, std::max(qreal(1.), r - l), std::max(qreal(1.), b - t));

	const auto dCell = isCellShape ? std::abs(cellWidth - _cellWidth) : 0.;
	const auto liquidActive = config.cursorLiquid
		&& (hop
			|| _motion > 0.35
			|| jump > 0.001
			|| dive > 0.001
			|| pulse > 0.001
			|| lunge > 0.001);
	const auto moving = (std::abs(signedDx) > 0.35)
		|| (std::abs(signedDy) > 0.35)
		|| (dCell > 0.35)
		|| liquidActive;
	if (!moving) {
		_x = targetX;
		_y = targetY;
		_targetHeight = lineHeight;
		_motion = 0.;
		if (isCellShape) {
			_cellWidth = cellWidth;
		}
	}

	auto color = (config.cursorColor == int(CaretColorMode::Accent))
		? accentColor
		: themeColor;
	if (config.cursorColor == int(CaretColorMode::Rainbow)) {
		color = RainbowColor(color, now);
	}

	const auto shouldBlink = config.cursorBlink && windowActive;
	const auto alpha = (shouldBlink && !moving)
		? blinkAlpha(now)
		: (_anchor = now, 1.);

	// A stretched caret passes behind the letters and lets them through.
	const auto spread = (shape == CaretShape::Underline)
		? 0.
		: Clamp01((rect.width() - baseW * 1.3) / (_targetHeight * 0.45));
	const auto veil = isCellShape
		? 1.
		: (1. - (1. - kWideCaretAlpha) * spread);
	const auto finalAlpha = alpha * shapeAlpha * veil;
	_shape = {
		.rect = rect,
		.radius = radius,
		.color = WithAlphaF(color, color.alphaF() * finalAlpha),
		.visible = (finalAlpha > 0.004),
		.wide = (spread > 0.),
	};

	auto trailing = config.cursorTrail && pruneTrail(now);
	if (!config.cursorTrail) {
		_trailSize = 0;
	} else if (moving) {
		rememberTrail(
			rect,
			radius,
			WithAlphaF(color, color.alphaF() * shapeAlpha * veil),
			now);
		trailing = true;
	}

	expireWaves(now, hop ? kHopMs : kJumpMs);
	const auto settling = moving
		|| trailing
		|| (config.cursorLiquid && _motion > 0.2)
		|| (_jumpTime != 0)
		|| (_diveTime != 0)
		|| (_pulseTime != 0)
		|| (_stretchTime != 0);
	if (settling) {
		return 0;
	}
	auto delay = shouldBlink ? untilNextFade(now) : crl::time(-1);
	if (config.cursorColor == int(CaretColorMode::Rainbow)) {
		delay = (delay < 0) ? kRainbowStepMs : std::min(delay, kRainbowStepMs);
	}
	return delay;
}

void LiquidSelection::reset() {
	_from = std::numeric_limits<qreal>::quiet_NaN();
	_lastFrame = 0;
}

bool LiquidSelection::isShown() const {
	return !std::isnan(_from);
}

bool LiquidSelection::advance(
		int targetA,
		int targetB,
		int maxLen,
		bool focused,
		crl::time now) {
	if (!focused || maxLen < 0) {
		reset();
		return false;
	}
	const auto a = std::clamp(std::min(targetA, targetB), 0, maxLen);
	const auto b = std::clamp(std::max(targetA, targetB), 0, maxLen);
	if (std::isnan(_from)) {
		if (a == b) {
			_rest = a;
			return false;
		}
		const auto seed = (_rest >= a - 1 && _rest <= b + 1)
			? qreal(_rest)
			: qreal(a + b) * 0.5;
		_from = std::clamp(seed, qreal(0.), qreal(maxLen));
		_to = _from;
		_lastFrame = 0;
	}
	const auto dtMs = (_lastFrame == 0)
		? 16.
		: std::clamp(float64(now - _lastFrame), 1., 50.);
	_lastFrame = now;
	const auto follow = 1. - std::pow(1. - kSelectionFollow, dtMs / 16.);
	const auto crawl = kSelectionCrawl * dtMs / 16.;
	_from = ApproachSelection(std::min(_from, qreal(maxLen)), qreal(a), follow, crawl);
	_to = ApproachSelection(std::min(_to, qreal(maxLen)), qreal(b), follow, crawl);
	if (a == b && _from == qreal(a) && _to == qreal(b)) {
		reset();
		_rest = a;
		return false;
	}
	return true;
}

crl::time LiquidSelection::drawTextEdit(
		QPainter &p,
		const TextAnimationConfig &config,
		not_null<const QTextEdit*> edit,
		const QPointF &shift,
		const QColor &accentColor,
		bool focused,
		crl::time now) {
	const auto doc = edit->document();
	const auto docLayout = doc ? doc->documentLayout() : nullptr;
	const auto vp = edit->viewport();
	if (!doc || !docLayout || !vp) {
		reset();
		return -1;
	}
	const auto maxPos = std::max(0, doc->characterCount() - 1);
	const auto cursor = edit->textCursor();
	const auto rawA = cursor.hasSelection() ? cursor.selectionStart() : cursor.position();
	const auto rawB = cursor.hasSelection() ? cursor.selectionEnd() : cursor.position();
	const auto a = std::clamp(std::min(rawA, rawB), 0, maxPos);
	const auto b = std::clamp(std::max(rawA, rawB), 0, maxPos);

	if (!advance(a, b, maxPos, focused, now)) {
		return -1;
	}

	const auto loOffset = std::min(_from, _to);
	const auto hiOffset = std::max(_from, _to);
	const auto fm = QFontMetricsF(edit->font());

	struct Spot {
		QTextBlock block;
		int lineIndex = -1;
		qreal x = 0.;
		bool valid = false;
	};
	const auto spotOf = [&](qreal offset) -> Spot {
		auto i = std::clamp(int(std::floor(offset)), 0, maxPos);
		const auto block = doc->findBlock(i);
		const auto layout = block.isValid() ? block.layout() : nullptr;
		if (!layout || layout->lineCount() <= 0) {
			return {};
		}
		const auto blockPos = block.position();
		const auto blockText = block.text();
		auto inBlock = std::clamp(i - blockPos, 0, int(blockText.size()));
		if (inBlock > 0
			&& inBlock < blockText.size()
			&& blockText.at(inBlock).isLowSurrogate()) {
			--inBlock;
			--i;
		}
		auto line = layout->lineForTextPosition(inBlock);
		if (!line.isValid()) {
			line = layout->lineAt(0);
		}
		if (!line.isValid()) {
			return {};
		}
		const auto blockRect = docLayout->blockBoundingRect(block);
		const auto originX = blockRect.left() + shift.x();
		auto x = line.cursorToX(inBlock);
		const auto fraction = offset - qreal(i);
		if (fraction > 0. && inBlock < blockText.size()) {
			const auto stepLen = (blockText.at(inBlock).isHighSurrogate()
				&& inBlock + 1 < blockText.size()
				&& blockText.at(inBlock + 1).isLowSurrogate())
				? 2
				: 1;
			const auto j = std::min(int(blockText.size()), inBlock + stepLen);
			const auto lineEnd = line.textStart() + line.textLength();
			auto nextX = x;
			if (j <= lineEnd) {
				nextX = line.cursorToX(j);
			} else {
				const auto adv = fm.horizontalAdvance(blockText.mid(inBlock, j - inBlock));
				nextX = (block.textDirection() == Qt::RightToLeft) ? (x - adv) : (x + adv);
			}
			x += (nextX - x) * std::min(1., fraction / qreal(std::max(1, j - inBlock)));
		}
		return {
			.block = block,
			.lineIndex = line.lineNumber(),
			.x = originX + x,
			.valid = true,
		};
	};

	const auto spotA = spotOf(loOffset);
	const auto spotB = spotOf(hiOffset);
	if (spotA.valid
		&& spotB.valid
		&& spotA.block.blockNumber() <= spotB.block.blockNumber()) {
		const auto scaleFactor = style::Scale() / 100.;
		const auto stem = kSelectionStemDip * scaleFactor;
		const auto spaceW = std::max(qreal(4.), fm.horizontalAdvance(u' '));
		const auto spread = Clamp01((hiOffset - loOffset) / kSelectionSpread);
		const auto vpH = qreal(vp->height());
		auto rects = std::vector<QRectF>();

		for (auto block = spotA.block; block.isValid(); block = block.next()) {
			const auto layout = block.layout();
			if (layout && layout->lineCount() > 0) {
				const auto blockRect = docLayout->blockBoundingRect(block);
				const auto origin = blockRect.topLeft() + shift;
				const auto rtl = (block.textDirection() == Qt::RightToLeft);
				const auto firstL = (block == spotA.block) ? spotA.lineIndex : 0;
				const auto lastL = (block == spotB.block)
					? std::min(spotB.lineIndex, layout->lineCount() - 1)
					: (layout->lineCount() - 1);
				for (auto l = firstL; l <= lastL; ++l) {
					const auto line = layout->lineAt(l);
					if (!line.isValid()) {
						continue;
					}
					const auto top = origin.y() + line.y();
					const auto bottom = top + line.height();
					if (bottom < 0. || top > vpH) {
						continue;
					}
					const auto inset = (bottom - top) * kSelectionInset * (1. - spread);
					const auto nat = line.naturalTextRect();
					const auto lo = origin.x() + nat.left();
					const auto hi = origin.x() + nat.right();
					const auto isFirst = (block == spotA.block && l == spotA.lineIndex);
					const auto isLast = (block == spotB.block && l == spotB.lineIndex);
					auto x0 = qreal(0.);
					auto x1 = qreal(0.);
					if (isFirst && isLast) {
						x0 = std::min(spotA.x, spotB.x);
						x1 = std::max(spotA.x, spotB.x);
					} else if (isFirst) {
						x0 = rtl ? lo : spotA.x;
						x1 = rtl ? spotA.x : hi;
					} else if (isLast) {
						x0 = rtl ? spotB.x : lo;
						x1 = rtl ? hi : spotB.x;
					} else {
						x0 = lo;
						x1 = hi;
					}
					if (x1 < x0) {
						std::swap(x0, x1);
					}
					if (!isLast && (x1 - x0 < spaceW)) {
						if (rtl) {
							x0 = x1 - spaceW;
						} else {
							x1 = x0 + spaceW;
						}
					}
					if (x1 - x0 < stem) {
						const auto mid = (x0 + x1) * 0.5;
						x0 = mid - stem * 0.5;
						x1 = mid + stem * 0.5;
					}
					const auto y0 = top + inset - (!isFirst ? 0.5 : 0.);
					const auto y1 = bottom - inset + (!isLast ? 0.5 : 0.);
					rects.emplace_back(x0, y0, x1 - x0, std::max(qreal(1.), y1 - y0));
				}
			}
			if (block == spotB.block) {
				break;
			}
		}

		if (!rects.empty()) {
			const auto path = BuildRoundedUnionPath(rects, kSelectionRadiusDip * scaleFactor);
			if (!path.isEmpty()) {
				const auto tint = (config.cursorColor == int(CaretColorMode::Rainbow))
					? RainbowColor(accentColor, now)
					: accentColor;
				const auto alpha = kSelectionBaseAlpha
					+ (kSelectionSolidAlpha - kSelectionBaseAlpha) * (1. - spread);
				p.save();
				auto hq = PainterHighQualityEnabler(p);
				p.setPen(Qt::NoPen);
				p.setBrush(WithAlphaF(tint, tint.alphaF() * alpha));
				p.drawPath(path);
				p.restore();
			}
		}
	}

	if (_from != qreal(a) || _to != qreal(b)) {
		return 0;
	}
	return (config.cursorColor == int(CaretColorMode::Rainbow))
		? kRainbowStepMs
		: crl::time(-1);
}

crl::time LiquidSelection::drawLineEdit(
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
		crl::time now) {
	if (!line.isValid()) {
		reset();
		return -1;
	}
	const auto maxPos = int(text.size());
	const auto hasSel = (selStart >= 0 && selEnd > selStart);
	const auto a = std::clamp(hasSel ? selStart : cursorPos, 0, maxPos);
	const auto b = std::clamp(hasSel ? selEnd : cursorPos, 0, maxPos);

	if (!advance(a, b, maxPos, focused, now)) {
		return -1;
	}

	const auto loOffset = std::min(_from, _to);
	const auto hiOffset = std::max(_from, _to);
	const auto spotX = [&](qreal offset) -> qreal {
		auto i = std::clamp(int(std::floor(offset)), 0, maxPos);
		if (i > 0 && i < maxPos && text.at(i).isLowSurrogate()) {
			--i;
		}
		auto x = line.cursorToX(i);
		const auto fraction = offset - qreal(i);
		if (fraction > 0. && i < maxPos) {
			const auto stepLen = (text.at(i).isHighSurrogate()
				&& i + 1 < maxPos
				&& text.at(i + 1).isLowSurrogate())
				? 2
				: 1;
			const auto j = std::min(maxPos, i + stepLen);
			const auto nextX = line.cursorToX(j);
			x += (nextX - x) * std::min(1., fraction / qreal(std::max(1, j - i)));
		}
		return topLeft.x() + x;
	};

	const auto xa = spotX(loOffset);
	const auto xb = spotX(hiOffset);
	auto x0 = std::min(xa, xb);
	auto x1 = std::max(xa, xb);
	const auto scaleFactor = style::Scale() / 100.;
	const auto stem = kSelectionStemDip * scaleFactor;
	const auto spread = Clamp01((hiOffset - loOffset) / kSelectionSpread);
	if (x1 - x0 < stem) {
		const auto mid = (x0 + x1) * 0.5;
		x0 = mid - stem * 0.5;
		x1 = mid + stem * 0.5;
	}
	const auto top = topLeft.y() + line.y();
	const auto inset = lineHeight * kSelectionInset * (1. - spread);
	const auto rect = QRectF(
		x0,
		top + inset,
		x1 - x0,
		std::max(qreal(1.), lineHeight - inset * 2.));
	const auto r = std::min({
		kSelectionRadiusDip * scaleFactor,
		rect.width() * 0.5,
		rect.height() * 0.5,
	});
	const auto tint = (config.cursorColor == int(CaretColorMode::Rainbow))
		? RainbowColor(accentColor, now)
		: accentColor;
	const auto alpha = kSelectionBaseAlpha
		+ (kSelectionSolidAlpha - kSelectionBaseAlpha) * (1. - spread);

	p.save();
	auto hq = PainterHighQualityEnabler(p);
	p.setPen(Qt::NoPen);
	p.setBrush(WithAlphaF(tint, tint.alphaF() * alpha));
	p.drawRoundedRect(rect, r, r);
	p.restore();

	if (_from != qreal(a) || _to != qreal(b)) {
		return 0;
	}
	return (config.cursorColor == int(CaretColorMode::Rainbow))
		? kRainbowStepMs
		: crl::time(-1);
}

void TextFlow::clear() {
	_runs.clear();
	_lastFrame = 0;
}

const TextFlow::Run *TextFlow::find(int position) const {
	for (const auto &run : _runs) {
		if (position >= run.start && position < run.end) {
			return &run;
		}
	}
	return nullptr;
}

qreal TextFlow::shiftAt(int position) const {
	const auto run = find(position);
	return run ? run->shift : 0.;
}

void TextFlow::rebuild(
		const std::vector<CapturedCluster> &was,
		const std::vector<CapturedCluster> &now,
		int pos,
		int removed,
		int added,
		crl::time time) {
	auto runs = std::vector<Run>();
	auto lastTop = 0.;
	auto extend = false;
	auto from = was.begin();
	for (const auto &cluster : now) {
		const auto before = (cluster.end <= pos);
		if (!before && cluster.start < pos + added) {
			extend = false;
			continue;
		}
		const auto start = before
			? cluster.start
			: (cluster.start - added + removed);
		while (from != was.end() && from->start < start) {
			++from;
		}
		if (from == was.end()) {
			break;
		} else if (from->start != start) {
			extend = false;
			continue;
		}
		const auto previous = find(start);
		const auto sameRow = std::abs(from->rect.top() - cluster.rect.top())
			< cluster.rect.height() * 0.5;
		auto shift = 0.;
		auto fadeStart = previous ? previous->fadeStart : crl::time(0);
		if (sameRow) {
			shift = from->rect.left()
				+ (previous ? previous->shift : 0.)
				- cluster.rect.left();
		} else if (std::abs(from->rect.left() - cluster.rect.left()) > 1.) {
			// Wrapped to another line, flying there would cross the text.
			fadeStart = time;
		}
		if (std::abs(shift) < kFlowSettle) {
			shift = 0.;
		}
		if (shift == 0. && !fadeStart) {
			extend = false;
			continue;
		}
		if (extend
			&& runs.back().fadeStart == fadeStart
			&& std::abs(runs.back().shift - shift) < 0.75
			&& std::abs(lastTop - cluster.rect.top()) < 1.) {
			runs.back().end = cluster.end;
		} else {
			runs.push_back({
				.start = cluster.start,
				.end = cluster.end,
				.shift = shift,
				.fadeStart = fadeStart,
			});
		}
		lastTop = cluster.rect.top();
		extend = true;
	}
	if (_runs.empty()) {
		_lastFrame = 0;
	}
	_runs = std::move(runs);
}

void TextFlow::addReveal(int start, int end, crl::time time) {
	// A revealed line replaces the shorter runs it covers.
	_runs.erase(
		std::remove_if(_runs.begin(), _runs.end(), [&](const Run &run) {
			return run.start < end && run.end > start;
		}),
		_runs.end());
	_runs.push_back({ .start = start, .end = end, .fadeStart = time });
}

void TextFlow::advance(const TextAnimationConfig &config, crl::time now) {
	if (_runs.empty()) {
		_lastFrame = 0;
		return;
	}
	const auto elapsed = _lastFrame
		? std::clamp(float64(now - _lastFrame), 0., 50.)
		: 0.;
	_lastFrame = now;
	const auto keep = std::pow(
		1. - kFlowFollow,
		elapsed / 16. * 300. / std::max(1, config.durationMs));
	for (auto &run : _runs) {
		run.shift *= keep;
		if (std::abs(run.shift) < kFlowSettle) {
			run.shift = 0.;
		}
		if (run.fadeStart && now >= run.fadeStart + kRevealMs) {
			run.fadeStart = 0;
		}
	}
	_runs.erase(
		std::remove_if(_runs.begin(), _runs.end(), [](const Run &run) {
			return run.shift == 0. && !run.fadeStart;
		}),
		_runs.end());
}

TextEditAnimator::TextEditAnimator(not_null<QTextEdit*> edit)
: _edit(edit)
, _lastScroll(
	edit->horizontalScrollBar()->value(),
	edit->verticalScrollBar()->value())
, _animation([this](crl::time) {
	stepAnimation();
	return _animation.animating();
})
, _wakeTimer([this] {
	if (WidgetWindowPaintable(_edit)) {
		repaintViewport();
	}
})
, _overlayHideTimer([this] {
	if (!hasOverlayContent()) {
		hideOverlay();
	}
}) {
	TextAnimationConfigChanges(
	) | rpl::on_next([this] {
		const auto &config = GetTextAnimationConfig();
		if (!config.enabled || !isInScope(config)) {
			ReleaseVector(_glyphs);
			ReleaseVector(_ghosts);
			_particles.clear();
			ReleaseVector(_snapshot);
			_lastPlainText.clear();
			_lastPlainText.squeeze();
			_lastPlainTextSynced = false;
			_snapshotDirty = true;
			_flow.clear();
			_revealFrom = _revealTill = -1;
			_caret.reset();
			_selection.reset();
			_animation.stop();
			_wakeTimer.cancel();
			hideOverlay();
		} else {
			if (!config.cursorEnabled) {
				_caret.reset();
			}
			if (!config.liquidSelection) {
				_selection.reset();
			}
			if (!config.ghosts) {
				ReleaseVector(_ghosts);
			}
			if (!config.particles) {
				_particles.clear();
			}
			_snapshotDirty = true;
			for (auto &g : _glyphs) {
				g.sharpImage = QImage();
				g.blurredImage = QImage();
				g.cachedBlurKey = -1;
			}
			for (auto &g : _ghosts) {
				g.sharpImage = QImage();
				g.blurredImage = QImage();
				g.cachedBlurKey = -1;
			}
			if (hasOverlayContent()) {
				syncOverlay(true);
			} else {
				hideOverlay();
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
	return HasPropertyOnSelfOrParent(_edit, kPreviewPropertyName);
}

bool TextEditAnimator::isInScope(const TextAnimationConfig &config) const {
	if (config.scope == int(TextAnimScope::All)) {
		return true;
	}
	return isPreview() || HasPropertyOnSelfOrParent(_edit, kComposePropertyName);
}

bool TextEditAnimator::hasOverlayContent() const {
	return !_glyphs.empty() || !_ghosts.empty() || !_particles.empty();
}

void TextEditAnimator::pruneGhosts(
		const TextAnimationConfig &config,
		crl::time now) {
	if (_ghosts.empty()) {
		return;
	}
	const auto duration = GhostDuration(config);
	for (auto i = int(_ghosts.size()) - 1; i >= 0; --i) {
		const auto &g = _ghosts[i];
		const auto expired = (g.wipeDuration > 0)
			? (now >= g.startTime + g.wipeDuration)
			: (now - g.startTime >= duration);
		if (expired) {
			_ghosts.erase(_ghosts.begin() + i);
		}
	}
}

void TextEditAnimator::captureSnapshot() {
	const auto doc = _edit->document();
	const auto docLayout = doc ? doc->documentLayout() : nullptr;
	const auto vp = _edit->viewport();
	if (!doc || !docLayout || !vp || vp->width() <= 0 || vp->height() <= 0) {
		_snapshot.clear();
		_snapshotDirty = true;
		return;
	}
	const auto yOffset = _edit->verticalScrollBar()->value();
	const auto marginY = std::max(qreal(40.), QFontMetricsF(_edit->font()).height() * 2.);
	const auto minY = qreal(yOffset) - marginY;
	const auto maxY = qreal(yOffset + vp->height()) + marginY;

	_snapshot.clear();
	const auto defaultFont = _edit->font();
	const auto defaultColor = _edit->palette().color(QPalette::Text);

	struct Row {
		QTextBlock block;
		QTextLine line;
		QRectF blockRect;
		qreal distance;
	};
	const auto cursor = _edit->textCursor();
	const auto anchorY = yOffset + std::clamp(_edit->cursorRect().center().y(), 0, vp->height());
	const auto xOffset = _edit->horizontalScrollBar()->value();
	auto rows = std::vector<Row>();
	for (auto block = doc->begin(); block.isValid(); block = block.next()) {
		const auto blockRect = docLayout->blockBoundingRect(block);
		if (blockRect.bottom() < minY) {
			continue;
		} else if (blockRect.top() > maxY) {
			break;
		}
		const auto layout = block.layout();
		const auto count = layout ? layout->lineCount() : 0;
		auto first = 0;
		auto limit = count;
		while (first < limit) {
			const auto mid = first + (limit - first) / 2;
			const auto line = layout->lineAt(mid);
			if (blockRect.top() + line.y() + line.height() < minY) {
				first = mid + 1;
			} else {
				limit = mid;
			}
		}
		for (auto i = first; i < count; ++i) {
			const auto line = layout->lineAt(i);
			const auto top = blockRect.top() + line.y();
			const auto bottom = top + line.height();
			if (bottom < minY) {
				continue;
			} else if (top > maxY) {
				break;
			}
			const auto margin = (bottom < yOffset || top > yOffset + vp->height())
				? qreal(vp->height()) + marginY
				: 0.;
			rows.push_back({ block, line, blockRect,
				margin + std::abs((top + bottom) / 2. - anchorY) });
		}
	}
	std::stable_sort(rows.begin(), rows.end(), [](const Row &a, const Row &b) {
		return a.distance < b.distance;
	});
	auto lastBlock = QTextBlock();
	auto blockText = QString();
	auto finder = QTextBoundaryFinder();
	for (const auto &row : rows) {
		const auto &block = row.block;
		const auto &line = row.line;
		const auto &blockRect = row.blockRect;
		const auto budget = kMaxSnapshotClusters - int(_snapshot.size());
		if (budget <= 0) {
			break;
		}
		const auto blockPos = block.position();
		if (lastBlock != block) {
			lastBlock = block;
			blockText = block.text();
			finder = QTextBoundaryFinder(QTextBoundaryFinder::Grapheme, blockText);
		}
		const auto start = line.textStart();
		const auto end = std::min(int(blockText.size()), start + line.textLength());
		auto ranges = std::vector<CharRange>();
		finder.setPosition(start);
		for (auto pos = start; pos < end;) {
			const auto boundary = int(finder.toNextBoundary());
			const auto next = (boundary > pos) ? std::min(boundary, end) : end;
			const auto x0 = blockRect.left() + line.cursorToX(pos);
			const auto x1 = blockRect.left() + line.cursorToX(next);
			if (std::max(x0, x1) >= xOffset - marginY
				&& std::min(x0, x1) <= xOffset + vp->width() + marginY
				&& !IsBlankCluster(blockText, pos, next)) {
				ranges.push_back({ pos, next });
			}
			pos = next;
		}
		auto first = 0;
		const auto count = int(ranges.size());
		if (count > budget) {
			const auto anchor = (block == cursor.block())
				? cursor.positionInBlock()
				: line.xToCursor(xOffset + vp->width() / 2. - blockRect.left());
			const auto it = std::lower_bound(ranges.begin(), ranges.end(), anchor,
				[](const CharRange &range, int pos) { return range.start < pos; });
			first = std::clamp(int(it - ranges.begin()) - budget / 2, 0, count - budget);
		}
		auto fragIt = block.begin();
		for (auto i = first; i < first + std::min(budget, count); ++i) {
			const auto posInBlock = ranges[i].start;
			const auto nextInBlock = ranges[i].end;
			const auto absStart = blockPos + posInBlock;
			const auto absEnd = blockPos + nextInBlock;
			while (!fragIt.atEnd()) {
				const auto f = fragIt.fragment();
				if (f.isValid() && f.position() + f.length() > absStart) {
					break;
				}
				++fragIt;
			}
			const auto charFmt = (!fragIt.atEnd() && fragIt.fragment().isValid())
				? fragIt.fragment().charFormat()
				: QTextCharFormat();
			const auto font = charFmt.font().resolve(defaultFont);
			const auto fgBrush = charFmt.foreground();
			const auto color = (fgBrush.style() != Qt::NoBrush)
				? fgBrush.color()
				: defaultColor;
			const auto clusterText = blockText.mid(posInBlock, nextInBlock - posInBlock);
			const auto isEmoji = (nextInBlock - posInBlock == 1)
				&& (blockText.at(posInBlock) == QChar::ObjectReplacementCharacter);
			auto emojiPixmap = QPixmap();
			if (isEmoji && charFmt.isImageFormat()) {
				const auto res = doc->resource(
					QTextDocument::ImageResource,
					QUrl(charFmt.toImageFormat().name()));
				if (res.canConvert<QPixmap>()) {
					emojiPixmap = res.value<QPixmap>();
				}
			}
			const auto x0 = line.cursorToX(posInBlock);
			const auto lineEnd = line.textStart() + line.textLength();
			auto x1 = (nextInBlock <= lineEnd) ? line.cursorToX(nextInBlock) : x0;
			if (std::abs(x1 - x0) < 0.1) {
				const auto adv = QFontMetricsF(font).horizontalAdvance(clusterText);
				x1 = x0 + std::max(adv, qreal(1.));
			}
			const auto left = blockRect.left() + std::min(x0, x1);
			const auto right = blockRect.left() + std::max(x0, x1);
			const auto top = blockRect.top() + line.y();
			const auto height = std::max(qreal(1.), line.height());
			const auto px = font.pixelSize();
			const auto fontSize = (px > 0)
				? qreal(px)
				: qreal(QFontMetricsF(font).height() * 0.75);
			_snapshot.push_back(CapturedCluster{
				.start = absStart,
				.end = absEnd,
				.text = clusterText,
				.font = font,
				.color = color,
				.rect = QRectF(left, top, std::max(qreal(1.), right - left), height),
				.baseline = top + line.ascent(),
				.fontSize = fontSize,
				.isEmoji = isEmoji,
				.emojiPixmap = std::move(emojiPixmap),
			});
		}
	}
	std::sort(_snapshot.begin(), _snapshot.end(), [](const auto &a, const auto &b) {
		return a.start < b.start;
	});
	_snapshotRevision = doc->revision();
	_snapshotViewportWidth = vp->width();
	_snapshotDirty = false;
}

QRect TextEditAnimator::computeOverlayDirtyRect(
		const TextAnimationConfig &config,
		crl::time now) const {
	if (!_overlay || !_overlay->parentWidget()) {
		return QRect();
	}
	const auto vp = _edit->viewport();
	if (!vp || !hasOverlayContent()) {
		return QRect();
	}
	const auto origin = vp->mapTo(_overlay->parentWidget(), QPoint(0, 0))
		- _overlay->pos();
	auto dirty = QRect();
	if (!_glyphs.empty()) {
		const auto gDirty = ComputeGlyphsDirtyRect(_glyphs, origin, config, now);
		if (gDirty.isEmpty()) {
			return _overlay->rect();
		}
		dirty = gDirty;
	}
	if (!_ghosts.empty()) {
		const auto ghDirty = ComputeGhostsDirtyRect(_ghosts, origin, config, now);
		dirty = dirty.isEmpty() ? ghDirty : dirty.united(ghDirty);
	}
	if (!_particles.empty()) {
		const auto pDirty = _particles.computeDirtyRect(origin);
		dirty = dirty.isEmpty() ? pDirty : dirty.united(pDirty);
	}
	return dirty;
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
	if (hasOverlayContent()) {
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
	if (!WidgetWindowPaintable(_edit)) {
		_animation.stop();
		hideOverlay();
		return;
	}
	const auto &config = GetTextAnimationConfig();
	if (!config.enabled || !isInScope(config)) {
		ReleaseVector(_glyphs);
		ReleaseVector(_ghosts);
		_particles.clear();
		ReleaseVector(_snapshot);
		_snapshotDirty = true;
		_flow.clear();
		_revealFrom = _revealTill = -1;
		_caret.reset();
		_selection.reset();
		syncTimers(-1);
		hideOverlay();
		return;
	}
	const auto now = crl::now();
	const auto xOffset = _edit->horizontalScrollBar()->value();
	const auto yOffset = _edit->verticalScrollBar()->value();
	const auto shift = QPointF(-xOffset, -yOffset);
	_lastScroll = QPoint(xOffset, yOffset);

	const auto prevGlyphCount = _glyphs.size();
	const auto prevGhostCount = _ghosts.size();
	const auto prevHadParticles = !_particles.empty();
	const auto flowing = !_flow.empty() || (_revealFrom >= 0);
	_flow.advance(config, now);
	measureGlyphs(shift, config, now);
	pruneGhosts(config, now);
	_particles.step(now);
	const auto glyphsExpired = (_glyphs.size() != prevGlyphCount);
	const auto hadInlineChange = (prevGhostCount != _ghosts.size())
		|| prevHadParticles
		|| !_ghosts.empty()
		|| !_particles.empty();
	_lastPaintNow = now;

	const auto hasOverlay = hasOverlayContent();
	if (hasOverlay) {
		syncOverlay();
	}
	const auto useOverlay = (_overlay && _overlay->isVisible());
	const auto caretDue = (_lastCaretDelay == 0)
		|| (_lastCaretDelay > 0 && now >= _nextCaretPaintTime);
	const auto selDue = (_lastSelectionDelay == 0)
		|| (_lastSelectionDelay > 0 && now >= _nextSelectionPaintTime);

	if (flowing || glyphsExpired || (!useOverlay && (hasOverlay || hadInlineChange)) || caretDue || selDue) {
		if (const auto vp = _edit->viewport()) {
			vp->update();
		}
	}
	if (useOverlay) {
		const auto currDirty = hasOverlay
			? computeOverlayDirtyRect(config, now)
			: QRect();
		invalidateOverlay(currDirty);
		if (!hasOverlay) {
			scheduleHideOverlay();
		}
	}
	if (!flowing && !hasOverlay && !caretDue && !selDue) {
		const auto remaining = CombineDelays(
			RemainingWakeDelay(_lastCaretDelay, _nextCaretPaintTime, now),
			RemainingWakeDelay(_lastSelectionDelay, _nextSelectionPaintTime, now));
		syncTimers(remaining);
	}
}

void TextEditAnimator::hideOverlay() {
	_overlayHideTimer.cancel();
	_lastOverlayDirtyRect = QRect();
	_lastVpSize = QSize();
	_overlayHasParticles = false;
	if (_overlay) {
		_overlay->hide();
	}
	if (_glyphs.empty() && _glyphs.capacity() > 0) {
		ReleaseVector(_glyphs);
	}
	if (_ghosts.empty() && _ghosts.capacity() > 0) {
		ReleaseVector(_ghosts);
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
	if (!hasOverlayContent()
		|| !config.enabled
		|| !isInScope(config)
		|| !_edit->isVisible()
		|| !vp
		|| vp->width() <= 0
		|| vp->height() <= 0) {
		hideOverlay();
		return;
	}
	const auto wantParticles = !_particles.empty();
	if (!force
		&& _overlay
		&& _overlay->isVisible()
		&& _overlay->parentWidget()
		&& (!wantParticles || _overlayHasParticles)) {
		const auto host = _overlay->parentWidget();
		const auto vpTopLeft = vp->mapTo(host, QPoint(0, 0));
		if (vpTopLeft == _lastVpPosInHost && vp->size() == _lastVpSize) {
			return;
		}
	}
	const auto useParticlesMargins = wantParticles || _overlayHasParticles;
	const auto overflow = ComputeOverflowMargins(config, useParticlesMargins);
	const auto initialDeficit = ComputeOverflowDeficit(
		vp->rect(),
		vp->size(),
		overflow);
	const auto found = FindOverlayHost(
		vp,
		vp->rect(),
		_edit,
		overflow,
		initialDeficit,
		useParticlesMargins);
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
				ReleaseVector(_glyphs);
				ReleaseVector(_ghosts);
				_particles.clear();
				ReleaseVector(_snapshot);
				_snapshotDirty = true;
				_lastOverlayDirtyRect = QRect();
				_lastVpSize = QSize();
				_overlayHasParticles = false;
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
		_overlayHasParticles = false;
		return;
	}
	_lastVpPosInHost = vpTopLeft;
	_lastVpSize = vp->size();
	_overlayHasParticles = useParticlesMargins;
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
	ReleaseVector(_glyphs);
	ReleaseVector(_ghosts);
	_particles.clear();
	ReleaseVector(_snapshot);
	_snapshotDirty = true;
	_flow.clear();
	_revealFrom = _revealTill = -1;
	_selection.reset();
	const auto &config = GetTextAnimationConfig();
	if (config.enabled && isInScope(config)) {
		_lastPlainText = _edit->document()->toPlainText();
		_lastPlainTextSynced = true;
	} else {
		_lastPlainText.clear();
		_lastPlainText.squeeze();
		_lastPlainTextSynced = false;
	}
	hideOverlay();
}

void TextEditAnimator::onPaletteChanged() {
	for (auto &glyph : _glyphs) {
		glyph.sharpImage = QImage();
		glyph.blurredImage = QImage();
		glyph.cachedBlurKey = -1;
	}
	for (auto &ghost : _ghosts) {
		ghost.sharpImage = QImage();
		ghost.blurredImage = QImage();
		ghost.cachedBlurKey = -1;
	}
	_snapshotDirty = true;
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
		for (auto &g : _ghosts) {
			g.rect.translate(delta);
			g.baseline += delta.y();
		}
		_snapshotDirty = true;
		if (hasOverlayContent()) {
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
		_selection.reset();
		ReleaseVector(_snapshot);
		_snapshotDirty = true;
		if (!hasOverlayContent()) {
			ReleaseVector(_glyphs);
			ReleaseVector(_ghosts);
			_particles.clear();
			syncTimers(-1);
		}
	} else {
		_caret.wake(crl::now());
	}
	repaintViewport();
}

void TextEditAnimator::onCursorMoved() {
	_caret.wake(crl::now());
	const auto &config = GetTextAnimationConfig();
	if (config.enabled
		&& isInScope(config)
		&& (config.cursorEnabled || config.liquidSelection)) {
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
	const auto length = int(text.size());
	if (from >= till || length <= 0) {
		return;
	}
	auto finder = QTextBoundaryFinder(QTextBoundaryFinder::Grapheme, text);
	const auto start = SnapGraphemeFloor(finder, from, length);
	const auto end = SnapGraphemeCeil(finder, till, length);
	if (end - start > kMaxAnimatedPasteLength) {
		return;
	}
	auto ranges = std::vector<CharRange>();
	for (auto pos = start; pos < end;) {
		finder.setPosition(pos);
		auto next = int(finder.toNextBoundary());
		if (next <= pos || next > end) {
			next = std::min(pos + 1, end);
		}
		if (!IsBlankCluster(text, pos, next)) {
			ranges.push_back({ pos, next });
		}
		pos = next;
	}
	const auto count = int(ranges.size());
	for (auto i = 0; i < count; ++i) {
		if (int(_glyphs.size()) >= kMaxAnimatingGlyphs) {
			break;
		}
		const auto &range = ranges[i];
		_glyphs.push_back(AnimatingGlyph{
			.start = range.start,
			.end = range.end,
			.startTime = now + WaveDelay(i, count),
			.isEmoji = (range.end - range.start == 1)
				&& (text.at(range.start) == QChar::ObjectReplacementCharacter),
		});
	}
}

void TextEditAnimator::onDocumentChanged(bool suppressAnimation, int insertionPosition) {
	const auto &config = GetTextAnimationConfig();
	const auto active = config.enabled && isInScope(config);
	if (!active) {
		ReleaseVector(_glyphs);
		ReleaseVector(_ghosts);
		_particles.clear();
		ReleaseVector(_snapshot);
		_lastPlainText.clear();
		_lastPlainText.squeeze();
		_lastPlainTextSynced = false;
		_snapshotDirty = true;
		_flow.clear();
		_revealFrom = _revealTill = -1;
		_selection.reset();
		hideOverlay();
		return;
	}
	const auto newText = _edit->document()->toPlainText();
	if (!_lastPlainTextSynced
		|| suppressAnimation
		|| (!_edit->isVisible() && !isPreview())) {
		_lastPlainText = newText;
		_lastPlainTextSynced = true;
		if (suppressAnimation) {
			ReleaseVector(_glyphs);
			ReleaseVector(_ghosts);
			_particles.clear();
			_selection.reset();
			hideOverlay();
		}
		_flow.clear();
		_revealFrom = _revealTill = -1;
		if (_edit->isVisible() || isPreview()) {
			captureSnapshot();
		} else {
			ReleaseVector(_snapshot);
			_snapshotDirty = true;
		}
		return;
	}
	if (newText == _lastPlainText) {
		return;
	}
	const auto oldText = _lastPlainText;
	auto diff = ComputeTextDiff(oldText, newText);
	DisambiguateEdit(oldText, newText, diff, _edit->textCursor().position(), insertionPosition);
	_lastPlainText = newText;

	shiftGlyphs(diff.pos, diff.removed, diff.added);

	const auto now = crl::now();
	const auto shift = QPointF(
		-_edit->horizontalScrollBar()->value(),
		-_edit->verticalScrollBar()->value());

	const auto comparable = !_snapshotDirty
		&& (_snapshotViewportWidth == _edit->viewport()->width());
	const auto was = base::take(_snapshot);
	captureSnapshot();
	if (comparable && !_snapshot.empty()) {
		_flow.advance(config, now);
		_flow.rebuild(was, _snapshot, diff.pos, diff.removed, diff.added, now);
	} else {
		_flow.clear();
	}

	if (diff.removed > 0
		&& diff.removed <= kMaxAnimatedDeletionLength
		&& (config.ghosts || config.particles)
		&& !was.empty()) {
		auto finder = QTextBoundaryFinder(QTextBoundaryFinder::Grapheme, oldText);
		const auto delStart = SnapGraphemeFloor(finder, diff.pos, int(oldText.size()));
		const auto delEnd = SnapGraphemeCeil(finder, diff.pos + diff.removed, int(oldText.size()));
		const auto vp = _edit->viewport();
		const auto vpBounds = vp ? QRectF(vp->rect()) : QRectF();
		auto cells = std::vector<GhostGlyph>();
		for (const auto &c : was) {
			if (c.end <= delStart || c.start >= delEnd) {
				continue;
			}
			const auto vpRect = c.rect.translated(shift);
			if (!vpBounds.isEmpty()
				&& (vpRect.bottom() < -c.fontSize || vpRect.top() > vpBounds.height() + c.fontSize)) {
				continue;
			}
			cells.push_back(GhostGlyph{
				.text = c.text,
				.font = c.font,
				.color = c.color,
				.rect = vpRect,
				.baseline = c.baseline + shift.y(),
				.fontSize = c.fontSize,
				.isEmoji = c.isEmoji,
				.emojiPixmap = c.emojiPixmap,
			});
			if (int(cells.size()) >= kMaxGhosts) {
				break;
			}
		}
		auto incoming = IncomingText();
		for (const auto &cluster : _snapshot) {
			if (cluster.start < diff.pos + diff.added) {
				continue;
			}
			const auto rect = cluster.rect.translated(shift);
			const auto moved = _flow.shiftAt(cluster.start);
			if (incoming.row.isEmpty() && moved > 0.) {
				incoming.row = rect;
				incoming.from = rect.left() + moved;
				incoming.to = rect.left();
			} else {
				incoming.covered.push_back(rect);
			}
		}
		if (!cells.empty()) {
			SpawnDeletionEffects(
				_ghosts,
				_particles,
				config,
				std::move(cells),
				vpBounds,
				incoming,
				diff.added > 0,
				now);
		}
	}

	if (diff.added > 0 && diff.added <= kMaxAnimatedPasteLength) {
		spawnGlyphs(newText, diff.pos, diff.pos + diff.added, now);
	}
	if (diff.added > 0) {
		_caret.onTyped(newText, diff.pos, diff.pos + diff.added, now);
	} else if (diff.removed > 0) {
		_caret.onErased(now);
	}
	if (!_edit->textCursor().hasSelection()) {
		_selection.reset();
	}
	_caret.wake(now);

	_revealFrom = _revealTill = -1;
	if (diff.added > kMaxAnimatedPasteLength) {
		// The lines get their final places only when the field is painted.
		_revealFrom = diff.pos;
		_revealTill = diff.pos + diff.added;
	}
	if (!_flow.empty() || _revealFrom >= 0) {
		repaintViewport();
		syncTimers(0);
	}
	if (hasOverlayContent()) {
		measureGlyphs(shift, config, now);
		_lastPaintNow = now;
		syncOverlay();
		repaintViewport();
		syncTimers(0);
	} else if (config.cursorEnabled || config.liquidSelection) {
		repaintViewport();
	}
}

void TextEditAnimator::startReveal(crl::time now) {
	const auto from = std::exchange(_revealFrom, -1);
	const auto till = std::exchange(_revealTill, -1);
	const auto doc = _edit->document();
	const auto docLayout = doc->documentLayout();
	const auto top = _edit->verticalScrollBar()->value();
	const auto bottom = top + _edit->viewport()->height();
	auto lines = std::vector<CharRange>();
	for (auto block = doc->findBlock(from);
			block.isValid() && block.position() < till;
			block = block.next()) {
		const auto blockTop = docLayout->blockBoundingRect(block).top();
		const auto layout = block.layout();
		const auto count = layout ? layout->lineCount() : 0;
		for (auto i = 0; i < count; ++i) {
			const auto line = layout->lineAt(i);
			const auto start = block.position() + line.textStart();
			const auto range = CharRange{
				std::max(from, start),
				std::min(till, start + line.textLength()),
			};
			const auto y = blockTop + line.y();
			if (y >= bottom) {
				break;
			} else if (range.start < range.end && y + line.height() > top) {
				lines.push_back(range);
			}
		}
	}
	const auto count = int(lines.size());
	const auto step = std::min(
		kRevealStepMs,
		kRevealMaxDelayMs / std::max(count, 1));
	for (auto i = 0; i < count; ++i) {
		_flow.addReveal(lines[i].start, lines[i].end, now + i * step);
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
	const auto useLiquidSel = config.liquidSelection && (_edit->hasFocus() || isPreview());
	const auto hasSel = selCursor.hasSelection() && !useLiquidSel;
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
		const auto flow = _flow.shiftAt(g.start);
		const auto left = origin.x() + std::min(x0, x1) + flow;
		const auto right = origin.x() + std::max(x0, x1) + flow;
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
		if (now < g.startTime) {
			continue;
		}
		const auto t = Clamp01(float64(now - g.startTime) / duration);
		if (g.isEmoji && docLayout) {
			p.save();
			const auto alpha = GlyphShown(config.easing, t);
			const auto center = g.rect.center();
			p.translate(center);
			if (config.scale) {
				const auto pop = std::max(0.01, ApplyPop(config.easing, t));
				p.scale(pop, pop);
			}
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

		PaintAppearingGlyph(p, g, QRect(QPoint(), vpSize), config, dpr, t);
	}
}

void TextEditAnimator::paintOverlay(QPainter &p, const QRect &clipRect) {
	const auto &config = GetTextAnimationConfig();
	const auto vp = _edit->viewport();
	if (!config.enabled
		|| !isInScope(config)
		|| _edit->isReadOnly()
		|| !_edit->isVisible()
		|| !hasOverlayContent()
		|| !vp
		|| !_overlay
		|| !_overlay->parentWidget()) {
		return;
	}
	const auto host = _overlay->parentWidget();
	const auto vpOriginInOverlay = vp->mapTo(host, QPoint(0, 0)) - _overlay->pos();
	const auto vpRectInOverlay = QRect(vpOriginInOverlay, vp->size());
	const auto now = _lastPaintNow ? _lastPaintNow : crl::now();
	const auto dpr = _overlay->devicePixelRatioF();

	if (!_glyphs.empty() || !_ghosts.empty()) {
		const auto overflow = ComputeOverflowMargins(config, false);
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
		if (!clip.isEmpty()) {
			p.save();
			p.setClipRect(clip);
			p.translate(vpOriginInOverlay);
			PaintGhosts(p, _ghosts, config, dpr, now);
			paintGlyphs(p, QPointF(-xOffset, -yOffset), vp->size(), dpr, config, now);
			p.restore();
		}
	}

	if (!_particles.empty()) {
		p.save();
		p.setClipRect(clipRect);
		p.translate(vpOriginInOverlay);
		_particles.paint(p);
		p.restore();
	}
}

bool TextEditAnimator::handlePaint(QPaintEvent *e, bool hasPreedit) {
	const auto &config = GetTextAnimationConfig();
	const auto inScope = config.enabled && isInScope(config);
	const auto nativeSelection = inScope && config.liquidSelection
		&& NeedsNativeSelection(_edit->textCursor());
	if (!inScope || nativeSelection || hasPreedit || _edit->isReadOnly()) {
		if (!inScope || nativeSelection) {
			ReleaseVector(_glyphs);
			ReleaseVector(_ghosts);
			_particles.clear();
			if (!inScope) {
				ReleaseVector(_snapshot);
				_lastPlainText.clear();
				_lastPlainText.squeeze();
				_lastPlainTextSynced = false;
				_snapshotDirty = true;
			}
			_flow.clear();
			_revealFrom = _revealTill = -1;
			_caret.reset();
			_selection.reset();
			syncTimers(-1);
		} else if (!_glyphs.empty()) {
			ReleaseVector(_glyphs);
		}
		scheduleHideOverlay();
		return false;
	}
	if (!_lastPlainTextSynced) {
		_lastPlainText = _edit->document()->toPlainText();
		_lastPlainTextSynced = true;
	}

	const auto now = crl::now();
	const auto xOffset = _edit->horizontalScrollBar()->value();
	const auto yOffset = _edit->verticalScrollBar()->value();
	const auto shift = QPointF(-xOffset, -yOffset);
	_lastScroll = QPoint(xOffset, yOffset);

	if (_snapshotViewportWidth != _edit->viewport()->width()) {
		_flow.clear();
	}
	_flow.advance(config, now);
	if (_revealFrom >= 0) {
		startReveal(now);
	}
	measureGlyphs(shift, config, now);
	pruneGhosts(config, now);
	_particles.step(now);
	_lastPaintNow = now;

	const auto vp = _edit->viewport();
	const auto doc = _edit->document();
	if (vp
		&& doc
		&& (_snapshotDirty
			|| _snapshotRevision != doc->revision()
			|| _snapshotViewportWidth != vp->width())) {
		captureSnapshot();
	}

	const auto preview = isPreview();
	const auto focused = _edit->hasFocus() || preview;
	const auto cursor = _edit->textCursor();
	const auto useLiquidSel = config.liquidSelection && focused;
	const auto hasOverlay = hasOverlayContent();
	const auto flowing = !_flow.empty();

	if (!config.cursorEnabled
		&& !hasOverlay
		&& !flowing
		&& (!useLiquidSel || (!cursor.hasSelection() && !_selection.isShown()))) {
		syncTimers(-1);
		scheduleHideOverlay();
		return false;
	}

	const auto dpr = vp->devicePixelRatioF();
	const auto clipRect = e->rect();
	const auto docLayout = doc->documentLayout();

	auto p = QPainter(vp);
	p.setClipRect(clipRect);

	auto selectionDelay = crl::time(-1);
	if (useLiquidSel) {
		selectionDelay = _selection.drawTextEdit(
			p,
			config,
			_edit,
			shift,
			st::windowBgActive->c,
			focused,
			now);
	} else if (_selection.isShown()) {
		_selection.reset();
	}

	auto caretDelay = crl::time(-1);
	if (config.cursorEnabled) {
		const auto cursorActive = focused
			&& _edit->isEnabled()
			&& !cursor.hasSelection()
			&& !_selection.isShown();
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
					auto next = int(finder.toNextBoundary());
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
		caretDelay = _caret.advance(
			config,
			targetRect,
			cellWidth,
			_edit->palette().color(QPalette::Text),
			st::windowBgActive->c,
			cursor.position(),
			isRtl,
			cursorActive,
			windowActive,
			qreal(0.),
			qreal(vp->width()),
			now);
		_caret.paintUnder(p, now);
	}

	QAbstractTextDocumentLayout::PaintContext ctx;
	for (const auto &extra : _edit->extraSelections()) {
		ctx.selections.append({ extra.cursor, extra.format });
	}
	ctx.palette = _edit->palette();
	if (!config.cursorEnabled
		&& _edit->hasFocus()
		&& _edit->isEnabled()
		&& !cursor.hasSelection()
		&& !_selection.isShown()) {
		ctx.cursorPosition = cursor.position();
	} else {
		ctx.cursorPosition = -1;
	}

	if (cursor.hasSelection() && !useLiquidSel) {
		QAbstractTextDocumentLayout::Selection sel;
		sel.cursor = cursor;
		const auto cg = focused ? QPalette::Active : QPalette::Inactive;
		sel.format.setBackground(ctx.palette.brush(cg, QPalette::Highlight));
		sel.format.setForeground(ctx.palette.brush(cg, QPalette::HighlightedText));
		ctx.selections.append(sel);
	}

	ctx.clip = QRectF(clipRect).translated(xOffset, yOffset);

	struct LineRun {
		QRectF rect;
		QPointF offset;
		float64 opacity = 1.;
	};
	struct LineBand {
		QTextBlock block;
		int lineIndex = 0;
		QRect bandRect;
		bool masked = false;
		std::vector<LineRun> runs;
	};
	auto bands = std::vector<LineBand>();
	const auto bandFor = [&](const QTextBlock &block, const QTextLine &line)
	-> LineBand& {
		for (auto &band : bands) {
			if (band.block == block && band.lineIndex == line.lineNumber()) {
				return band;
			}
		}
		const auto blockRect = docLayout->blockBoundingRect(block);
		const auto top = blockRect.top() + shift.y() + line.y();
		const auto topI = int(std::floor(top));
		const auto bottomI = int(std::ceil(top + line.height()));
		bands.push_back({
			.block = block,
			.lineIndex = line.lineNumber(),
			.bandRect = QRect(0, topI, vp->width(), std::max(1, bottomI - topI)),
		});
		return bands.back();
	};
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
			bandFor(block, line).masked = true;
		}
	}
	auto excludeBounds = QRectF(clipRect);
	for (const auto &run : _flow.runs()) {
		const auto block = doc->findBlock(run.start);
		const auto layout = block.isValid() ? block.layout() : nullptr;
		if (!layout
			|| layout->lineCount() <= 0
			|| NeedsNativeSelection(block.text())) {
			continue;
		}
		const auto line = layout->lineForTextPosition(run.start - block.position());
		if (!line.isValid()) {
			continue;
		}
		const auto lineEnd = line.textStart() + line.textLength();
		const auto till = std::min(run.end - block.position(), lineEnd);
		const auto origin = docLayout->blockBoundingRect(block).left() + shift.x();
		const auto left = origin + line.cursorToX(run.start - block.position());
		const auto right = origin + line.cursorToX(till);
		if (right <= left) {
			continue;
		}
		const auto shown = !run.fadeStart
			? 1.
			: SmoothStep(float64(now - run.fadeStart) / float64(kRevealMs));
		auto &band = bandFor(block, line);
		// Whole device pixels keep the letter spacing steady on the way.
		const auto snap = [&](qreal value) {
			return std::round(value * dpr) / dpr;
		};
		const auto offset = QPointF(
			snap(run.shift),
			snap(-style::ConvertScaleExact(kFlowLiftDip) * (1. - shown)));
		excludeBounds = excludeBounds.united(QRectF(clipRect).translated(-offset));
		band.runs.push_back({
			.rect = QRectF(
				left,
				band.bandRect.top(),
				(till >= lineEnd)
					? (std::max(right, qreal(vp->width()) + std::abs(run.shift)) - left)
					: (right - left),
				band.bandRect.height()),
			.offset = offset,
			.opacity = shown,
		});
	}
	auto textExclude = QPainterPath();
	if (!fallbackExclude.empty()) {
		auto exclude = QPainterPath();
		exclude.setFillRule(Qt::WindingFill);
		for (const auto &r : fallbackExclude) {
			exclude.addRect(r);
		}
		textExclude.addRect(excludeBounds);
		textExclude = textExclude.subtracted(exclude.simplified());
	}

	p.save();
	if (!bands.empty()) {
		auto region = QRegion(clipRect);
		for (const auto &band : bands) {
			region -= band.bandRect;
		}
		p.setClipRegion(region, Qt::IntersectClip);
	}
	if (!textExclude.isEmpty()) {
		p.setClipPath(textExclude, Qt::IntersectClip);
	}
	p.translate(-xOffset, -yOffset);
	docLayout->draw(&p, ctx);
	p.restore();

	if (!bands.empty()) {
		const auto defaultFont = _edit->font();
		const auto defaultPenColor = ctx.palette.color(QPalette::Text);
		for (const auto &ml : bands) {
			const auto blockLayout = ml.block.layout();
			if (!blockLayout || ml.lineIndex >= blockLayout->lineCount()) {
				continue;
			}
			const auto line = blockLayout->lineAt(ml.lineIndex);
			if (!line.isValid()) {
				continue;
			}

			const auto blockRect = docLayout->blockBoundingRect(ml.block);
			const auto origin = blockRect.topLeft() + shift;
			auto localLayout = std::optional<QTextLayout>();
			auto dx = qreal(0.);
			auto dy = qreal(0.);
			if (ml.masked) {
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

				localLayout.emplace(
					lineText,
					blockLayout->font().resolve(defaultFont));
				auto opt = blockLayout->textOption();
				opt.setWrapMode(QTextOption::NoWrap);
				localLayout->setTextOption(opt);
				localLayout->setFormats(formats);
				localLayout->beginLayout();
				auto localLine = localLayout->createLine();
				if (localLine.isValid()) {
					localLine.setLineWidth(line.width());
					localLine.setPosition(QPointF(0., 0.));
				}
				localLayout->endLayout();

				dx = localLine.isValid() ? (line.x() - localLine.x()) : line.x();
				dy = localLine.isValid() ? (line.ascent() - localLine.ascent()) : 0.;
			}

			const auto drawText = [&](
					const QRectF &rect,
					const QPointF &offset,
					float64 opacity) {
				if (rect.isEmpty() || opacity <= 0.) {
					return;
				}
				p.save();
				p.setClipRect(QRectF(clipRect), Qt::IntersectClip);
				p.setClipRect(rect.translated(offset), Qt::IntersectClip);
				p.setOpacity(opacity);
				p.translate(offset);
				if (!textExclude.isEmpty()) {
					p.setClipPath(textExclude, Qt::IntersectClip);
				}
				if (ml.masked) {
					p.setPen(defaultPenColor);
					localLayout->draw(
						&p,
						QPointF(origin.x() + dx, origin.y() + line.y() + dy));
				} else {
					auto bandCtx = ctx;
					bandCtx.cursorPosition = -1;
					bandCtx.clip = QRectF(ml.bandRect).translated(
						xOffset,
						yOffset);
					p.translate(-xOffset, -yOffset);
					docLayout->draw(&p, bandCtx);
				}
				p.restore();
			};
			auto runs = ml.runs;
			std::sort(runs.begin(), runs.end(), [](const auto &a, const auto &b) {
				return a.rect.left() < b.rect.left();
			});
			const auto band = QRectF(ml.bandRect);
			auto from = band.left();
			for (const auto &run : runs) {
				drawText(
					QRectF(from, band.top(), run.rect.left() - from, band.height()),
					QPointF(),
					1.);
				from = std::max(from, run.rect.right());
			}
			drawText(
				QRectF(from, band.top(), band.right() - from, band.height()),
				QPointF(),
				1.);
			for (const auto &run : runs) {
				drawText(run.rect, run.offset, run.opacity);
			}

			p.save();
			p.setClipRect(clipRect.intersected(ml.bandRect), Qt::IntersectClip);
			// This band was excluded from the document's native cursor pass.
			if (ctx.cursorPosition >= 0 && cursor.block() == ml.block) {
				const auto inBlock = cursor.positionInBlock();
				const auto cursorLine = blockLayout->lineForTextPosition(inBlock);
				if (cursorLine.isValid() && cursorLine.lineNumber() == ml.lineIndex) {
					blockLayout->drawCursor(
						&p,
						origin - blockLayout->position(),
						inBlock,
						_edit->cursorWidth());
				}
			}
			p.restore();
		}
	}

	const auto useOverlay = (_overlay && _overlay->isVisible());
	if (hasOverlay) {
		if (!useOverlay) {
			PaintGhosts(p, _ghosts, config, dpr, now);
			paintGlyphs(p, shift, vp->size(), dpr, config, now);
			_particles.paint(p);
		}
	} else if (useOverlay) {
		scheduleHideOverlay();
	}

	if (config.cursorEnabled) {
		_caret.paintOver(p);
	}

	_lastCaretDelay = caretDelay;
	_nextCaretPaintTime = (caretDelay > 0) ? (now + caretDelay) : 0;
	_lastSelectionDelay = selectionDelay;
	_nextSelectionPaintTime = (selectionDelay > 0) ? (now + selectionDelay) : 0;
	const auto nextDelay = (hasOverlay || flowing)
		? crl::time(0)
		: CombineDelays(caretDelay, selectionDelay);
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
	if (WidgetWindowPaintable(_edit)) {
		repaintEdit();
	}
})
, _overlayHideTimer([this] {
	if (!hasOverlayContent()) {
		hideOverlay();
	}
}) {
	LineEditRegistry().emplace(edit.get(), this);

	TextAnimationConfigChanges(
	) | rpl::on_next([this] {
		const auto &config = GetTextAnimationConfig();
		if (!config.enabled || !isInScope(config)) {
			ReleaseVector(_glyphs);
			ReleaseVector(_ghosts);
			_particles.clear();
			_caret.reset();
			_selection.reset();
			_animation.stop();
			_wakeTimer.cancel();
			hideOverlay();
		} else {
			if (!config.cursorEnabled) {
				_caret.reset();
			}
			if (!config.liquidSelection) {
				_selection.reset();
			}
			if (!config.ghosts) {
				ReleaseVector(_ghosts);
			}
			if (!config.particles) {
				_particles.clear();
			}
			for (auto &g : _glyphs) {
				g.sharpImage = QImage();
				g.blurredImage = QImage();
				g.cachedBlurKey = -1;
			}
			for (auto &g : _ghosts) {
				g.sharpImage = QImage();
				g.blurredImage = QImage();
				g.cachedBlurKey = -1;
			}
			if (hasOverlayContent()) {
				syncOverlay(true);
			} else {
				hideOverlay();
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

bool LineEditAnimator::isInScope(const TextAnimationConfig &config) const {
	if (config.scope == int(TextAnimScope::All)) {
		return true;
	}
	return HasPropertyOnSelfOrParent(_edit, kComposePropertyName)
		|| HasPropertyOnSelfOrParent(_edit, kPreviewPropertyName);
}

bool LineEditAnimator::hasOverlayContent() const {
	return !_glyphs.empty() || !_ghosts.empty() || !_particles.empty();
}

void LineEditAnimator::pruneGhosts(
		const TextAnimationConfig &config,
		crl::time now) {
	if (_ghosts.empty()) {
		return;
	}
	const auto duration = GhostDuration(config);
	for (auto i = int(_ghosts.size()) - 1; i >= 0; --i) {
		const auto &g = _ghosts[i];
		const auto expired = (g.wipeDuration > 0)
			? (now >= g.startTime + g.wipeDuration)
			: (now - g.startTime >= duration);
		if (expired) {
			_ghosts.erase(_ghosts.begin() + i);
		}
	}
}

QRect LineEditAnimator::computeOverlayDirtyRect(
		const TextAnimationConfig &config,
		crl::time now) const {
	if (!_overlay || !_overlay->parentWidget() || !hasOverlayContent()) {
		return QRect();
	}
	const auto origin = _edit->mapTo(_overlay->parentWidget(), QPoint(0, 0))
		- _overlay->pos();
	auto dirty = QRect();
	if (!_glyphs.empty()) {
		const auto gDirty = ComputeGlyphsDirtyRect(_glyphs, origin, config, now);
		if (gDirty.isEmpty()) {
			return _overlay->rect();
		}
		dirty = gDirty;
	}
	if (!_ghosts.empty()) {
		const auto ghDirty = ComputeGhostsDirtyRect(_ghosts, origin, config, now);
		dirty = dirty.isEmpty() ? ghDirty : dirty.united(ghDirty);
	}
	if (!_particles.empty()) {
		const auto pDirty = _particles.computeDirtyRect(origin);
		dirty = dirty.isEmpty() ? pDirty : dirty.united(pDirty);
	}
	return dirty;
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
	if (hasOverlayContent()) {
		syncOverlay();
	}
	_edit->update();
	if (_overlay && _overlay->isVisible()) {
		const auto now = _lastPaintNow ? _lastPaintNow : crl::now();
		invalidateOverlay(computeOverlayDirtyRect(config, now));
	}
}

void LineEditAnimator::stepAnimation() {
	if (!WidgetWindowPaintable(_edit)) {
		_animation.stop();
		hideOverlay();
		return;
	}
	const auto &config = GetTextAnimationConfig();
	if (!config.enabled || !isInScope(config)) {
		ReleaseVector(_glyphs);
		ReleaseVector(_ghosts);
		_particles.clear();
		clearTail();
		_caret.reset();
		_selection.reset();
		syncTimers(-1);
		hideOverlay();
		return;
	}
	const auto now = crl::now();
	const auto duration = crl::time(std::max(1, config.durationMs));
	const auto textLen = int(_edit->displayText().size());

	const auto prevGlyphCount = _glyphs.size();
	const auto prevGhostCount = _ghosts.size();
	const auto prevHadParticles = !_particles.empty();
	for (auto i = int(_glyphs.size()) - 1; i >= 0; --i) {
		const auto &g = _glyphs[i];
		if (now - g.startTime >= duration
			|| g.start < 0
			|| g.end > textLen
			|| g.start >= g.end) {
			_glyphs.erase(_glyphs.begin() + i);
		}
	}
	const auto wasFlowing = (_tailStart >= 0);
	if (_tailStart >= textLen) {
		clearTail();
	}
	advanceTail(config, now);
	const auto flowing = (_tailStart >= 0);
	pruneGhosts(config, now);
	_particles.step(now);
	const auto glyphsExpired = (_glyphs.size() != prevGlyphCount);
	const auto hadInlineChange = (prevGhostCount != _ghosts.size())
		|| prevHadParticles
		|| !_ghosts.empty()
		|| !_particles.empty();
	_lastPaintNow = now;

	const auto hasOverlay = hasOverlayContent();
	if (hasOverlay) {
		syncOverlay();
	}
	const auto useOverlay = (_overlay && _overlay->isVisible());
	const auto caretDue = (_lastCaretDelay == 0)
		|| (_lastCaretDelay > 0 && now >= _nextCaretPaintTime);
	const auto selDue = (_lastSelectionDelay == 0)
		|| (_lastSelectionDelay > 0 && now >= _nextSelectionPaintTime);

	if (wasFlowing || glyphsExpired || (!useOverlay && (hasOverlay || hadInlineChange)) || caretDue || selDue) {
		_edit->update();
	}
	if (useOverlay) {
		const auto currDirty = hasOverlay
			? computeOverlayDirtyRect(config, now)
			: QRect();
		invalidateOverlay(currDirty);
		if (!hasOverlay) {
			scheduleHideOverlay();
		}
	}
	if (!flowing && !hasOverlay && !caretDue && !selDue) {
		const auto remaining = CombineDelays(
			RemainingWakeDelay(_lastCaretDelay, _nextCaretPaintTime, now),
			RemainingWakeDelay(_lastSelectionDelay, _nextSelectionPaintTime, now));
		syncTimers(remaining);
	}
}

void LineEditAnimator::hideOverlay() {
	_overlayHideTimer.cancel();
	_lastOverlayDirtyRect = QRect();
	_lastContentSize = QSize();
	_overlayHasParticles = false;
	if (_overlay) {
		_overlay->hide();
	}
	if (_glyphs.empty() && _glyphs.capacity() > 0) {
		ReleaseVector(_glyphs);
	}
	if (_ghosts.empty() && _ghosts.capacity() > 0) {
		ReleaseVector(_ghosts);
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
	if (!hasOverlayContent()
		|| !config.enabled
		|| !isInScope(config)
		|| !isEligible(false)
		|| !_edit->isVisible()
		|| contentRect.width() <= 0
		|| contentRect.height() <= 0) {
		hideOverlay();
		return;
	}
	const auto wantParticles = !_particles.empty();
	if (!force
		&& _overlay
		&& _overlay->isVisible()
		&& _overlay->parentWidget()
		&& (!wantParticles || _overlayHasParticles)) {
		const auto host = _overlay->parentWidget();
		const auto contentTopLeft = _edit->mapTo(host, contentRect.topLeft());
		if (contentTopLeft == _lastContentPosInHost
			&& contentRect.size() == _lastContentSize) {
			return;
		}
	}
	const auto useParticlesMargins = wantParticles || _overlayHasParticles;
	const auto overflow = ComputeOverflowMargins(config, useParticlesMargins);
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
		initialDeficit,
		useParticlesMargins);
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
				ReleaseVector(_glyphs);
				ReleaseVector(_ghosts);
				_particles.clear();
				_lastOverlayDirtyRect = QRect();
				_lastContentSize = QSize();
				_overlayHasParticles = false;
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
		_overlayHasParticles = false;
		return;
	}
	_lastContentPosInHost = contentTopLeft;
	_lastContentSize = contentRect.size();
	_overlayHasParticles = useParticlesMargins;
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
	for (auto &g : _ghosts) {
		g.sharpImage = QImage();
		g.blurredImage = QImage();
		g.cachedBlurKey = -1;
	}
	repaintEdit();
}

void LineEditAnimator::onFocusChanged(bool focused) {
	if (!focused) {
		_caret.reset();
		_selection.reset();
		if (!hasOverlayContent()) {
			ReleaseVector(_glyphs);
			ReleaseVector(_ghosts);
			_particles.clear();
			syncTimers(-1);
		}
	} else {
		_caret.wake(crl::now());
	}
	repaintEdit();
}

void LineEditAnimator::onCursorMoved() {
	_caret.wake(crl::now());
	const auto &config = GetTextAnimationConfig();
	if (config.enabled
		&& isInScope(config)
		&& (config.cursorEnabled || config.liquidSelection)) {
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
	const auto length = int(text.size());
	if (from >= till || length <= 0) {
		return;
	}
	auto finder = QTextBoundaryFinder(QTextBoundaryFinder::Grapheme, text);
	const auto start = SnapGraphemeFloor(finder, from, length);
	const auto end = SnapGraphemeCeil(finder, till, length);
	if (end - start > kMaxAnimatedPasteLength) {
		return;
	}
	auto ranges = std::vector<CharRange>();
	for (auto pos = start; pos < end;) {
		finder.setPosition(pos);
		auto next = int(finder.toNextBoundary());
		if (next <= pos || next > end) {
			next = std::min(pos + 1, end);
		}
		if (!IsBlankCluster(text, pos, next)) {
			ranges.push_back({ pos, next });
		}
		pos = next;
	}
	const auto count = int(ranges.size());
	for (auto i = 0; i < count; ++i) {
		if (int(_glyphs.size()) >= kMaxAnimatingGlyphs) {
			break;
		}
		const auto &range = ranges[i];
		_glyphs.push_back(AnimatingGlyph{
			.start = range.start,
			.end = range.end,
			.startTime = now + WaveDelay(i, count),
		});
	}
}

void LineEditAnimator::clearTail() {
	_tailStart = -1;
	_tailShift = 0.;
	_tailFrame = 0;
}

void LineEditAnimator::moveTail(
		const QString &wasText,
		const QString &nowText,
		int wasPosition,
		int nowPosition) {
	if (nowPosition >= nowText.size()
		|| NeedsNativeSelection(wasText)
		|| NeedsNativeSelection(nowText)) {
		clearTail();
		return;
	}
	const auto offset = [&](const QString &text, int position) {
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
		return line.isValid() ? line.cursorToX(position) : 0.;
	};
	const auto kept = (_tailStart >= 0 && wasPosition >= _tailStart)
		? _tailShift
		: 0.;
	_tailLeft = offset(nowText, nowPosition);
	_tailShift = offset(wasText, wasPosition) + kept - _tailLeft;
	if (std::abs(_tailShift) < kFlowSettle) {
		clearTail();
		return;
	}
	if (_tailStart < 0) {
		_tailFrame = 0;
	}
	_tailStart = nowPosition;
}

void LineEditAnimator::advanceTail(
		const TextAnimationConfig &config,
		crl::time now) {
	if (_tailStart < 0) {
		return;
	}
	const auto elapsed = _tailFrame
		? std::clamp(float64(now - _tailFrame), 0., 50.)
		: 0.;
	_tailFrame = now;
	_tailShift *= std::pow(
		1. - kFlowFollow,
		elapsed / 16. * 300. / std::max(1, config.durationMs));
	if (std::abs(_tailShift) < kFlowSettle) {
		clearTail();
	}
}

void LineEditAnimator::onTextChanged(const QString &text) {
	if (text.isEmpty()) {
		_glyphs.clear();
		clearTail();
		if (!hasOverlayContent()) {
			hideOverlay();
		}
	}
}

void LineEditAnimator::onTextEdited(
		const QString &wasText,
		const QString &nowText) {
	const auto &config = GetTextAnimationConfig();
	const auto active = config.enabled && isInScope(config);
	if (!active || !isEligible(false) || !_edit->isVisible()) {
		if (!active) {
			_glyphs.clear();
			_ghosts.clear();
			_particles.clear();
			_selection.reset();
			hideOverlay();
		}
		clearTail();
		return;
	}
	if (nowText == wasText) {
		return;
	}
	auto diff = ComputeTextDiff(wasText, nowText);
	DisambiguateEdit(wasText, nowText, diff, _edit->cursorPosition());
	shiftGlyphs(diff.pos, diff.removed, diff.added);

	const auto now = crl::now();
	advanceTail(config, now);
	moveTail(
		wasText,
		nowText,
		diff.pos + diff.removed,
		diff.pos + diff.added);
	if (diff.removed > 0
		&& diff.removed <= kMaxAnimatedDeletionLength
		&& (config.ghosts || config.particles)) {
		auto oldLayout = QTextLayout(wasText, _edit->font());
		auto oldLine = QTextLine();
		auto oldMetrics = LineEditLayoutMetrics();
		auto tmpHscroll = _hscroll;
		BuildLineEditLayout(
			_edit,
			wasText,
			_lastTextMargins,
			oldLayout,
			oldLine,
			oldMetrics,
			tmpHscroll,
			false);
		if (oldLine.isValid()
			&& oldMetrics.contentRect.width() > 0
			&& oldMetrics.contentRect.height() > 0) {
			auto finder = QTextBoundaryFinder(QTextBoundaryFinder::Grapheme, wasText);
			const auto len = int(wasText.size());
			const auto start = SnapGraphemeFloor(finder, diff.pos, len);
			const auto end = SnapGraphemeCeil(finder, diff.pos + diff.removed, len);
			const auto editFont = _edit->font();
			const auto defaultColor = _edit->palette().color(QPalette::Text);
			const auto top = oldMetrics.topLeft.y() + oldLine.y();
			const auto baseline = top + oldLine.ascent();
			auto cells = std::vector<GhostGlyph>();
			auto pos = start;
			while (pos < end && int(cells.size()) < kMaxGhosts) {
				finder.setPosition(pos);
				auto next = int(finder.toNextBoundary());
				if (next <= pos || next > end) {
					next = std::min(pos + 1, end);
				}
				if (!IsBlankCluster(wasText, pos, next)) {
					const auto x0 = oldLine.cursorToX(pos);
					const auto x1 = oldLine.cursorToX(next);
					const auto left = oldMetrics.topLeft.x() + std::min(x0, x1);
					const auto right = oldMetrics.topLeft.x() + std::max(x0, x1);
					const auto rect = QRectF(
						left,
						top,
						std::max(qreal(1.), right - left),
						oldMetrics.lineHeight);
					if (rect.right() > oldMetrics.contentRect.left()
						&& rect.left() < oldMetrics.contentRect.right() + 1) {
						cells.push_back(GhostGlyph{
							.text = wasText.mid(pos, next - pos),
							.font = editFont,
							.color = defaultColor,
							.rect = rect,
							.baseline = baseline,
							.fontSize = oldMetrics.fontSize,
						});
					}
				}
				pos = next;
			}
			auto incoming = IncomingText();
			if (_tailStart >= 0 && _tailShift > 0.) {
				incoming.to = oldMetrics.topLeft.x() + _tailLeft;
				incoming.from = incoming.to + _tailShift;
				incoming.row = QRectF(
					incoming.to,
					top,
					_tailShift,
					oldMetrics.lineHeight);
			}
			if (!cells.empty()) {
				SpawnDeletionEffects(
					_ghosts,
					_particles,
					config,
					std::move(cells),
					QRectF(oldMetrics.contentRect),
					incoming,
					diff.added > 0,
					now);
			}
		}
	}

	if (diff.added > 0) {
		// Only the end of a long paste is visible in a single line.
		const auto till = diff.pos + diff.added;
		spawnGlyphs(
			nowText,
			std::max(diff.pos, till - kMaxAnimatedPasteLength + 2),
			till,
			now);
	}
	if (diff.added > 0) {
		_caret.onTyped(nowText, diff.pos, diff.pos + diff.added, now);
	} else if (diff.removed > 0) {
		_caret.onErased(now);
	}
	if (!_edit->hasSelectedText()) {
		_selection.reset();
	}
	_caret.wake(now);
	if (hasOverlayContent()) {
		_lastPaintNow = now;
		syncOverlay();
		repaintEdit();
		syncTimers(0);
	} else if (_tailStart >= 0) {
		repaintEdit();
		syncTimers(0);
	} else if (config.cursorEnabled || config.liquidSelection) {
		repaintEdit();
	}
}

bool LineEditAnimator::wantsCustomPaint(bool hasPreedit) {
	const auto &config = GetTextAnimationConfig();
	if (!config.enabled || !isInScope(config) || !isEligible(hasPreedit)) {
		return false;
	}
	if (config.liquidSelection && _edit->hasSelectedText()
		&& NeedsNativeSelection(_edit->displayText())) {
		_glyphs.clear();
		_ghosts.clear();
		_particles.clear();
		clearTail();
		_selection.reset();
		_caret.reset();
		syncTimers(-1);
		hideOverlay();
		return false;
	}
	return config.cursorEnabled
		|| (_tailStart >= 0)
		|| hasOverlayContent()
		|| (config.liquidSelection
			&& (_edit->hasSelectedText() || _selection.isShown()));
}

void LineEditAnimator::paintOverlay(QPainter &p, const QRect &clipRect) {
	const auto &config = GetTextAnimationConfig();
	if (!config.enabled
		|| !isInScope(config)
		|| !isEligible(false)
		|| !_edit->isVisible()
		|| !hasOverlayContent()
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
	const auto now = _lastPaintNow ? _lastPaintNow : crl::now();
	const auto dpr = _overlay->devicePixelRatioF();

	if (!_glyphs.empty() || !_ghosts.empty()) {
		const auto contentInOverlay = metrics.contentRect.translated(editOriginInOverlay);
		const auto overflow = ComputeOverflowMargins(config, false);
		const auto allowLeft = (_hscroll <= 0);
		const auto allowRight = (metrics.widthUsed - _hscroll <= metrics.lineRect.width() + 1);
		const auto glyphClip = contentInOverlay.adjusted(
			allowLeft ? -overflow.left : 0,
			-overflow.top,
			allowRight ? overflow.right : 0,
			overflow.bottom);

		const auto clip = clipRect.intersected(glyphClip);
		if (!clip.isEmpty()) {
			p.save();
			p.setClipRect(clip);
			p.translate(editOriginInOverlay);
			PaintGhosts(p, _ghosts, config, dpr, now);
			PaintLineEditGlyphs(p, metrics, _glyphs, config, dpr, now);
			p.restore();
		}
	}

	if (!_particles.empty()) {
		p.save();
		p.setClipRect(clipRect);
		p.translate(editOriginInOverlay);
		_particles.paint(p);
		p.restore();
	}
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
	pruneGhosts(config, now);
	if (_tailStart >= int(text.size())) {
		clearTail();
	}
	advanceTail(config, now);
	_particles.step(now);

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
		const auto shiftDelta = QPointF(oldHscroll - _hscroll, 0.);
		_caret.shiftBy(shiftDelta);
		for (auto &g : _ghosts) {
			g.rect.translate(shiftDelta);
		}
		if (_tailStart >= 0) {
			_tailShift += (_hscroll - oldHscroll);
			if (std::abs(_tailShift) < kFlowSettle) {
				clearTail();
			}
		}
	}

	const auto cursorPos = std::clamp(_edit->cursorPosition(), 0, int(text.size()));
	const auto &topLeft = metrics.topLeft;
	const auto lineHeight = metrics.lineHeight;
	const auto fontSize = metrics.fontSize;
	const auto editFont = _edit->font();
	const auto defaultColor = _edit->palette().color(QPalette::Text);
	const auto focused = _edit->hasFocus();
	const auto useLiquidSel = config.liquidSelection && focused;
	const auto hasSel = _edit->hasSelectedText();
	const auto selStart = hasSel ? _edit->selectionStart() : -1;
	const auto selEnd = hasSel ? (selStart + _edit->selectedText().size()) : -1;
	const auto selCg = focused ? QPalette::Active : QPalette::Inactive;
	const auto selColor = (hasSel && !useLiquidSel)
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
		const auto flow = (_tailStart >= 0 && g.start >= _tailStart)
			? _tailShift
			: 0.;
		const auto left = topLeft.x() + std::min(x0, x1) + flow;
		const auto right = topLeft.x() + std::max(x0, x1) + flow;
		const auto top = topLeft.y() + line.y();
		const auto newRect = QRectF(
			left,
			top,
			std::max(qreal(1.), right - left),
			lineHeight);
		const auto clusterText = text.mid(g.start, g.end - g.start);
		const auto color = (hasSel && !useLiquidSel && g.start >= selStart && g.end <= selEnd)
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

	const auto selections = useLiquidSel
		? QVector<QTextLayout::FormatRange>()
		: BuildLineEditSelections(_edit);
	const auto paintClip = r.intersected(clipRect);

	p.save();
	p.setPen(defaultColor);

	auto selectionDelay = crl::time(-1);
	p.save();
	p.setClipRect(paintClip, Qt::IntersectClip);
	if (useLiquidSel) {
		selectionDelay = _selection.drawLineEdit(
			p,
			config,
			line,
			text,
			topLeft,
			lineHeight,
			selStart,
			selEnd,
			cursorPos,
			st::windowBgActive->c,
			focused,
			now);
	} else if (_selection.isShown()) {
		_selection.reset();
	}
	auto caretDelay = crl::time(-1);
	if (config.cursorEnabled) {
		const auto cursorActive = focused
			&& _edit->isEnabled()
			&& !hasSel
			&& !_selection.isShown();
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
				auto next = int(finder.toNextBoundary());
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
		caretDelay = _caret.advance(
			config,
			targetRect,
			cellWidth,
			_edit->palette().color(QPalette::Text),
			st::windowBgActive->c,
			cursorPos,
			isRtl,
			cursorActive,
			windowActive,
			qreal(r.left()),
			qreal(r.right() + 1),
			now);
		_caret.paintUnder(p, now);
	}
	if (_tailStart >= 0 && line.isValid()) {
		const auto shift = std::round(_tailShift * dpr) / dpr;
		const auto edge = topLeft.x() + line.cursorToX(_tailStart);
		p.save();
		p.setClipRect(
			QRectF(r.left(), r.top(), edge - r.left(), r.height()),
			Qt::IntersectClip);
		layout.draw(&p, topLeft, selections);
		p.restore();
		p.save();
		p.setClipRect(
			QRectF(edge + shift, r.top(), r.right() + 1 - edge - shift, r.height()),
			Qt::IntersectClip);
		layout.draw(&p, topLeft + QPointF(shift, 0.), selections);
		p.restore();
	} else {
		layout.draw(&p, topLeft, selections, paintClip);
	}
	p.restore();

	const auto useOverlay = (_overlay && _overlay->isVisible());
	const auto hasOverlay = hasOverlayContent();
	if (hasOverlay) {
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
			PaintGhosts(p, _ghosts, config, dpr, now);
			PaintLineEditGlyphs(
				p,
				metrics,
				_glyphs,
				config,
				dpr,
				now);
			_particles.paint(p);
			p.restore();
		}
	} else if (useOverlay) {
		scheduleHideOverlay();
	}

	p.setClipRect(paintClip, Qt::IntersectClip);

	if (config.cursorEnabled) {
		_caret.paintOver(p);
	} else if (focused
		&& _edit->isEnabled()
		&& !hasSel
		&& !_selection.isShown()
		&& line.isValid()) {
		layout.drawCursor(&p, topLeft, cursorPos, 1);
	}

	p.restore();

	_lastCaretDelay = caretDelay;
	_nextCaretPaintTime = (caretDelay > 0) ? (now + caretDelay) : 0;
	_lastSelectionDelay = selectionDelay;
	_nextSelectionPaintTime = (selectionDelay > 0) ? (now + selectionDelay) : 0;
	const auto nextDelay = (hasOverlay || _tailStart >= 0)
		? crl::time(0)
		: CombineDelays(caretDelay, selectionDelay);
	syncTimers(nextDelay);
}

} // namespace Opex
