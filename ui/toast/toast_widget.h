// This file is part of Desktop App Toolkit,
// a set of libraries for developing nice desktop applications.
//
// For license and copyright information please follow this link:
// https://github.com/desktop-app/legal/blob/master/LEGAL
//
#pragma once

#include "ui/toast/toast.h"
#include "ui/text/text.h"
#include "ui/rp_widget.h"
#include "ui/round_rect.h"

namespace Ui::Toast::internal {

class Widget;

// Only transitions use a snapshot so links and buttons stay native.
class Presentation {
public:
	virtual ~Presentation() = default;
	[[nodiscard]] virtual int widthFor(int natural) = 0;
	[[nodiscard]] virtual QRect geometry(
		QSize content,
		float64 level,
		bool hiding) = 0;
	virtual void paint(QPainter &p, const QImage *content) = 0;

	crl::time extraDuration = 0;
};

using PresentationFactory = Fn<std::unique_ptr<Presentation>(
	not_null<Widget*>,
	Config&)>;
void SetPresentationFactory(PresentationFactory factory);

class Widget final : public RpWidget {
public:
	Widget(QWidget *parent, Config &&config);

	// shownLevel=1 completely visible, shownLevel=0 completely invisible
	void setShownLevel(float64 shownLevel, bool hiding);
	[[nodiscard]] crl::time animationDuration(bool hiding) const;
	[[nodiscard]] Presentation *presentation() const;
	[[nodiscard]] QImage contentSnapshot();

	void parentResized();

private:
	void paintEvent(QPaintEvent *e) override;

	void updateGeometry();
	void paintBackground(QPainter &p);
	void paintToProxy();
	void disableChildrenPaintOnce();
	void toggleChildrenPaint(bool enable);
	void scheduleChildrenPaintRestore();

	const std::unique_ptr<Presentation> _presentation;
	const not_null<const style::Toast*> _st;
	RoundRect _roundRect;
	RectPart _attach = RectPart::None;
	rpl::variable<int> _addToAttach;

	float64 _shownLevel = 0;
	QImage _shownProxy;

	object_ptr<RpWidget> _content;
	Fn<void(float64)> _updateShownGeometry;

	bool _childrenPaintDisabled : 1 = false;
	bool _childrenPaintRestoreScheduled : 1 = false;
	bool _adaptive : 1 = false;
	bool _hiding : 1 = false;

};

} // namespace Ui::Toast::internal
