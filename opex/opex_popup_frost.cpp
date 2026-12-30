#include "opex/opex_popup_frost.h"

#include "ui/image/image_prepare.h"
#include "ui/painter.h"
#include "ui/ui_utility.h"
#include "ui/widgets/popup_menu.h"

#include <QtCore/QPointer>
#include <QtCore/QVariant>
#include <QtGui/QPainterPath>

namespace Opex {

struct PopupFrost {
	QPointer<QWidget> owner;
	int blur = 0;
	int opacity = 0;
	QImage image;
};

} // namespace Opex

Q_DECLARE_METATYPE(Opex::PopupFrost)

namespace Opex {
namespace {

constexpr auto kProperty = "opexPopupFrost";
constexpr auto kHasImageProperty = "opexPopupFrostReady";
constexpr auto kDownscale = 4;

[[nodiscard]] QImage Capture(
		not_null<Ui::PopupMenu*> menu,
		const PopupFrost &frost) {
	const auto owner = frost.owner.data();
	if (!owner || !owner->isVisible() || menu->size().isEmpty()) {
		return {};
	}
	const auto blur = style::ConvertScale(frost.blur);
	const auto radius = std::max(1, qRound(2.4 * blur / kDownscale));
	const auto pad = radius * kDownscale;
	const auto area = QRect(
		owner->mapFromGlobal(menu->pos()),
		menu->size()).adjusted(-pad, -pad, pad, pad);
	const auto visible = area.intersected(owner->rect());
	if (visible.isEmpty()) {
		return {};
	}
	auto tint = menu->st().menu.itemBg->c;
	tint.setAlpha(255);
	auto image = QImage(area.size(), QImage::Format_RGB32);
	if (image.isNull()) {
		return {};
	}
	image.fill(tint);
	{
		auto p = QPainter(&image);
		Ui::RenderWidget(p, owner, visible.topLeft() - area.topLeft(), visible);
	}
	const auto small = image.size() / kDownscale;
	image = Images::BlurLargeImage(image.scaled(
		small,
		Qt::IgnoreAspectRatio,
		Qt::SmoothTransformation), radius);
	if (image.isNull()) {
		return {};
	}
	{
		auto p = QPainter(&image);
		tint.setAlphaF(frost.opacity / 100.);
		p.fillRect(image.rect(), tint);
	}
	return image.copy(image.rect().adjusted(radius, radius, -radius, -radius));
}

} // namespace

void EnablePopupFrost(not_null<Ui::PopupMenu*> menu, int blur, int opacity) {
	if (const auto parent = menu->parentWidget()) {
		menu->setProperty(kProperty, QVariant::fromValue(PopupFrost{
			.owner = parent->window(),
			.blur = blur,
			.opacity = opacity,
		}));
	}
}

void PreparePopupFrost(not_null<Ui::PopupMenu*> menu, Ui::PopupMenu *parent) {
	const auto source = parent ? parent : menu.get();
	auto frost = source->property(kProperty).value<PopupFrost>();
	if (!frost.owner || !menu->useTransparency()) {
		menu->setProperty(kHasImageProperty, false);
		return;
	}
	const auto guard = QPointer<Ui::PopupMenu>(menu.get());
	frost.image = Capture(menu, frost);
	if (guard) {
		const auto ready = !frost.image.isNull();
		guard->setProperty(kProperty, QVariant::fromValue(frost));
		guard->setProperty(kHasImageProperty, ready);
	}
}

void ClearPopupFrostImage(not_null<Ui::PopupMenu*> menu) {
	menu->setProperty(kHasImageProperty, false);
	const auto variant = menu->property(kProperty);
	if (!variant.isValid()) {
		return;
	}
	auto frost = variant.value<PopupFrost>();
	if (!frost.image.isNull()) {
		frost.image = QImage();
		menu->setProperty(kProperty, QVariant::fromValue(frost));
	}
}

bool HasPopupFrost(const QWidget *widget) {
	return widget->window()->property(kHasImageProperty).toBool();
}

void PaintPopupFrost(
		QPainter &p,
		const QWidget *widget,
		const QRect &bounds,
		QPoint offset,
		float64 radius) {
	const auto window = widget->window();
	const auto image = window->property(kProperty).value<PopupFrost>().image;
	if (image.isNull() || bounds.isEmpty()) {
		return;
	}
	p.save();
	if (radius > 0.) {
		auto path = QPainterPath();
		path.addRoundedRect(bounds, radius, radius);
		p.setRenderHint(QPainter::Antialiasing);
		p.setClipPath(path, Qt::IntersectClip);
	} else {
		p.setClipRect(bounds, Qt::IntersectClip);
	}
	p.setRenderHint(QPainter::SmoothPixmapTransform);
	p.drawImage(window->rect().translated(-offset), image);
	p.restore();
}

} // namespace Opex
