#include "taskbar-overlay.hpp"

#include <obs-frontend-api.h>

#include <QColor>
#include <QImage>
#include <QPainter>
#include <QApplication>
#include <QIcon>
#include <QPen>
#include <QPixmap>
#include <QPointer>
#include <QSystemTrayIcon>
#include <QRectF>
#include <QWidget>

#include <cstring>


namespace {

QPointer<QSystemTrayIcon> g_tray;
QIcon g_tray_original;
qint64 g_tray_applied_key = 0;
bool g_tray_dot_shown = false;

QSystemTrayIcon *find_obs_tray(QWidget *main_window)
{
	if (main_window) {
		const auto trays = main_window->findChildren<QSystemTrayIcon *>();
		if (!trays.isEmpty())
			return trays.first();
	}
	for (QWidget *top : QApplication::topLevelWidgets()) {
		const auto trays = top->findChildren<QSystemTrayIcon *>();
		if (!trays.isEmpty())
			return trays.first();
	}
	return nullptr;
}

QIcon with_red_dot(const QIcon &base)
{
	QPixmap pixmap = base.pixmap(64, 64);
	if (pixmap.isNull())
		return QIcon();
	{
		QPainter painter(&pixmap);
		painter.setRenderHint(QPainter::Antialiasing, true);
		const qreal w = pixmap.width();
		const qreal h = pixmap.height();
		const qreal d = w * 0.46;
		painter.setPen(QPen(QColor(110, 0, 0), w * 0.03));
		painter.setBrush(QColor(232, 17, 35));
		painter.drawEllipse(QRectF(w * 0.02, h - d - h * 0.02, d, d)); // bottom-left
	}
	return QIcon(pixmap);
}

} // namespace

namespace playlink {

void update_tray_icon_dot(QWidget *main_window, bool active)
{
	if (active) {
		QSystemTrayIcon *tray = find_obs_tray(main_window);
		if (!tray)
			return;
		const qint64 key = tray->icon().cacheKey();
		if (g_tray == tray && g_tray_dot_shown && key == g_tray_applied_key)
			return; // already showing our dotted icon
		// Treat whatever OBS currently shows as the original (OBS may have changed it).
		const QIcon original = tray->icon();
		const QIcon dotted = with_red_dot(original);
		if (dotted.isNull())
			return;
		g_tray_original = original;
		tray->setIcon(dotted);
		g_tray = tray;
		g_tray_applied_key = tray->icon().cacheKey();
		g_tray_dot_shown = true;
		return;
	}
	if (g_tray_dot_shown && g_tray) {
		// Restore only if OBS has not replaced our icon in the meantime.
		if (g_tray->icon().cacheKey() == g_tray_applied_key)
			g_tray->setIcon(g_tray_original);
	}
	g_tray_dot_shown = false;
}

void release_tray_icon_dot()
{
	update_tray_icon_dot(nullptr, false);
	g_tray = nullptr;
	g_tray_original = QIcon();
}

} // namespace playlink

#ifdef _WIN32

#include <windows.h>
#include <shobjidl.h>

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

namespace {

ITaskbarList3 *g_taskbar = nullptr;
HICON g_icon = nullptr;
bool g_shown = false;
int g_ticks = 0;

HICON make_red_dot_icon()
{
	const int size = 32;
	QImage image(size, size, QImage::Format_ARGB32);
	image.fill(Qt::transparent);
	{
		QPainter painter(&image);
		painter.setRenderHint(QPainter::Antialiasing, true);
		painter.setPen(QPen(QColor(110, 0, 0), 1.5));
		painter.setBrush(QColor(232, 17, 35));
		painter.drawEllipse(QRectF(3.0, 3.0, size - 6.0, size - 6.0));
	}

	BITMAPINFO info = {};
	info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	info.bmiHeader.biWidth = size;
	info.bmiHeader.biHeight = -size; // top-down
	info.bmiHeader.biPlanes = 1;
	info.bmiHeader.biBitCount = 32;
	info.bmiHeader.biCompression = BI_RGB;

	void *bits = nullptr;
	HDC screen = GetDC(nullptr);
	HBITMAP color = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
	ReleaseDC(nullptr, screen);
	if (!color || !bits)
		return nullptr;
	std::memcpy(bits, image.constBits(), static_cast<size_t>(size) * size * 4);

	HBITMAP mask = CreateBitmap(size, size, 1, 1, nullptr);
	ICONINFO icon_info = {};
	icon_info.fIcon = TRUE;
	icon_info.hbmMask = mask;
	icon_info.hbmColor = color;
	HICON icon = CreateIconIndirect(&icon_info);
	DeleteObject(color);
	if (mask)
		DeleteObject(mask);
	return icon;
}

bool ensure_taskbar()
{
	if (g_taskbar)
		return true;
	ITaskbarList3 *taskbar = nullptr;
	if (FAILED(CoCreateInstance(__uuidof(TaskbarList), nullptr, CLSCTX_INPROC_SERVER, __uuidof(ITaskbarList3),
				    reinterpret_cast<void **>(&taskbar))) ||
	    !taskbar)
		return false;
	if (FAILED(taskbar->HrInit())) {
		taskbar->Release();
		return false;
	}
	g_taskbar = taskbar;
	return true;
}

} // namespace

namespace playlink {

void update_taskbar_overlay(QWidget *main_window, bool active)
{
	if (!main_window)
		return;
	if (!active && !g_shown)
		return;
	if (!ensure_taskbar())
		return;

	HWND hwnd = reinterpret_cast<HWND>(main_window->winId());
	if (active) {
		if (!g_icon)
			g_icon = make_red_dot_icon();
		if (!g_icon)
			return;
		// Apply on change and then every few seconds, in case OBS cleared its overlay.
		if (!g_shown || (++g_ticks % 5) == 0)
			g_taskbar->SetOverlayIcon(hwnd, g_icon, L"Streaming");
		g_shown = true;
		return;
	}

	g_shown = false;
	g_ticks = 0;
	// Leave the overlay alone when OBS itself is streaming/recording.
	if (!obs_frontend_streaming_active() && !obs_frontend_recording_active())
		g_taskbar->SetOverlayIcon(hwnd, nullptr, L"");
}

void release_taskbar_overlay(QWidget *main_window)
{
	if (g_shown && main_window && g_taskbar && !obs_frontend_streaming_active() &&
	    !obs_frontend_recording_active())
		g_taskbar->SetOverlayIcon(reinterpret_cast<HWND>(main_window->winId()), nullptr, L"");
	g_shown = false;
	if (g_taskbar) {
		g_taskbar->Release();
		g_taskbar = nullptr;
	}
	if (g_icon) {
		DestroyIcon(g_icon);
		g_icon = nullptr;
	}
}

} // namespace playlink

#else // !_WIN32

namespace playlink {

void update_taskbar_overlay(QWidget *, bool) {}
void release_taskbar_overlay(QWidget *) {}

} // namespace playlink

#endif
