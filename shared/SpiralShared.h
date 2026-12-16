/*
 * paths and names shared by the tweak, the settings pane and the installer daemon.
 *
 * requests flow from mobile to root through a file in a mobile owned directory, which
 * launchd watches; sandboxed apps cannot write there, unlike a darwin notification which
 * any process can post. status flows back through a root owned file plus a notification.
 */
#ifndef SPIRAL_SHARED_H
#define SPIRAL_SHARED_H

#define SPIRAL_ROOT_DIR "/Library/Spiral"
/* written by the daemon only after every file is in place; the tweak stays inert without it */
#define SPIRAL_INSTALLED_MARKER SPIRAL_ROOT_DIR "/installed"
#define SPIRAL_STATUS_PATH SPIRAL_ROOT_DIR "/status.plist"

#define SPIRAL_REQUEST_DIR "/var/mobile/Library/Spiral"
#define SPIRAL_REQUEST_PATH SPIRAL_REQUEST_DIR "/request.plist"

#define SPIRAL_STATUS_NOTIFICATION "com.spiral.status-changed"

/* request.plist keys */
#define SPIRAL_KEY_ACTION "Action"
#define SPIRAL_KEY_NONCE "Nonce"
#define SPIRAL_ACTION_INSTALL "install"
#define SPIRAL_ACTION_REMOVE "remove"
#define SPIRAL_ACTION_CANCEL "cancel"
/* springboard only picks up the capability hook at launch, so a finished install needs one */
#define SPIRAL_ACTION_RESPRING "respring"

/* status.plist keys */
#define SPIRAL_KEY_STATE "State"
#define SPIRAL_KEY_PROGRESS "Progress"   /* 0.0 to 1.0 within the current state */
#define SPIRAL_KEY_DETAIL "Detail"       /* short human readable line */
#define SPIRAL_KEY_ERROR "Error"
#define SPIRAL_KEY_HANDLED_NONCE "HandledNonce"
#define SPIRAL_KEY_NEEDS_RESPRING "NeedsRespring"

/* states */
#define SPIRAL_STATE_IDLE "idle"
#define SPIRAL_STATE_DOWNLOADING "downloading"
#define SPIRAL_STATE_INSTALLING "installing"
#define SPIRAL_STATE_REMOVING "removing"
#define SPIRAL_STATE_INSTALLED "installed"
#define SPIRAL_STATE_FAILED "failed"

#define SPIRAL_SUPPORTED_VERSION "5.1.1"

#endif
