#pragma once

class QPainter;
class QPoint;
class QRect;
class QWidget;

namespace Ui {
class PopupMenu;
} // namespace Ui

namespace Opex {

void EnablePopupFrost(not_null<Ui::PopupMenu*> menu, int blur, int opacity);
void PreparePopupFrost(not_null<Ui::PopupMenu*> menu, Ui::PopupMenu *parent);
[[nodiscard]] bool HasPopupFrost(const QWidget *widget);
void PaintPopupFrost(
	QPainter &p,
	const QWidget *widget,
	const QRect &bounds,
	QPoint offset,
	bool rounded = false);

} // namespace Opex
