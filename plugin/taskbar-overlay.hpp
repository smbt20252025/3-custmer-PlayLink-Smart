#pragma once

class QWidget;

namespace playlink {

// Shows (active = true) or clears (active = false) a red "streaming" dot on the
// OBS taskbar icon, like OBS does for its own streams/recordings.  Windows only;
// a no-op on other platforms.  Cheap to call from a periodic timer.
void update_taskbar_overlay(QWidget *main_window, bool active);

// Clears the overlay (if this plugin set it) and frees the icon/COM objects.
void release_taskbar_overlay(QWidget *main_window);

} // namespace playlink
