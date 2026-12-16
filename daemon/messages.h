/*
 * every message the installer shows in settings, in one place so the wording can be edited.
 * the placeholders (%s, %ld, %llu) must stay in the same order and type: the compiler checks them.
 */
#ifndef SPIRAL_MESSAGES_H
#define SPIRAL_MESSAGES_H

/* progress shown under the status row */
#define MSG_DETAIL_CONNECTING "Connecting to Apple"
#define MSG_DETAIL_STREAMING "Downloading restore image from Apple"
#define MSG_DETAIL_READING_LOCAL "Reading restore image"
#define MSG_DETAIL_UNPACKING "Unpacking Siri"
#define MSG_DETAIL_PLACING "Placing files"

/* download from apple */
#define MSG_URL_NOT_HTTPS "The manifest download address is not HTTPS."
#define MSG_URL_INVALID "The download address is invalid."
#define MSG_REQUEST_FAILED "Could not create the download."
#define MSG_OPEN_FAILED "Could not open the connection to Apple."
#define MSG_CONNECT_FAILED "The connection to Apple failed. Check Wi-Fi and try again."
#define MSG_NO_HEADERS "The server sent no response headers."
#define MSG_REDIRECT_NOT_HTTPS "The download was redirected away from HTTPS."
#define MSG_WRONG_FILE "The server sent a different file than expected."
#define MSG_HTTP_STATUS "The server answered with HTTP status %ld."
#define MSG_CONNECTION_LOST "The connection failed while downloading."
#define MSG_DATA_UNREADABLE "The downloaded data could not be read; the file on the server may have changed."
#define MSG_DOWNLOAD_SHORT "The download ended before all needed data arrived."
#define MSG_STALLED "The download stalled. Check Wi-Fi and try again."

/* local restore image, used with spirald --install-local */
#define MSG_LOCAL_OPEN "Cannot open %s."
#define MSG_LOCAL_WRONG_FILE "%s is not the iPhone 4S 5.1.1 restore image (size differs)."
#define MSG_LOCAL_SHORT "The restore image ended early."
#define MSG_LOCAL_UNREADABLE "The restore image could not be read: %s."

/* checks before installing */
#define MSG_UNSUPPORTED_DEVICE "Spiral supports only iPhone and iPod touch on iOS 5.1.1."
#define MSG_MANIFEST_MISSING "Spiral's manifest is missing or damaged. Reinstall the package."
#define MSG_MANIFEST_INVALID "Spiral's manifest could not be read (%s). Reinstall the package."
#define MSG_BAD_PATH "Bad path %s."
#define MSG_NOT_A_FOLDER "%s exists and is not a folder."
#define MSG_FILE_EXISTS "%s already exists. Spiral will not overwrite files it did not install."
#define MSG_JOB_EXISTS "%s already exists. Spiral will not overwrite it."
#define MSG_PARENT_MISSING "The folder %s is missing; this does not look like a stock iOS 5.1.1 system."
#define MSG_NO_SPACE_SYSTEM "Not enough free space on the system partition (%llu MB needed)."
#define MSG_NO_SPACE "Not enough free space (%llu MB needed)."

/* download cache */
#define MSG_CACHE_CREATE "Cannot create the download cache."
#define MSG_CACHE_CREATE_REASON "Cannot create the download cache (%s)."
#define MSG_CACHE_READ "Cannot read the download cache (%s)."
#define MSG_DOWNLOAD_INCOMPLETE "The download was incomplete (%s)."

/* unpacking and placing files */
#define MSG_BAD_SYMLINK "Bad symlink %s."
#define MSG_SIGN_FAILED "Signing %s failed. Is ldid installed?"
#define MSG_REBUILD_FAILED "%s could not be rebuilt (%s)."
#define MSG_STAGING_FAILED "Cannot create the staging folder."
#define MSG_JOURNAL_FAILED "Cannot write the install journal."
#define MSG_CREATE_FAILED "Cannot create %s (%s)."
#define MSG_APPEARED "%s appeared during the install."
#define MSG_PLACE_FAILED "Cannot place %s (%s)."
#define MSG_WRITE_FAILED "Cannot write %s."
#define MSG_RECORD_FAILED "Cannot record the installed files."
#define MSG_CANCELLED "Cancelled."
#define MSG_OUT_OF_MEMORY "Out of memory."

/* removal */
#define MSG_REMOVE_START_FAILED "Cannot start removal (%s)."
#define MSG_RECORD_DAMAGED "The install record is damaged; nothing was removed."
#define MSG_RECORD_FOREIGN "The install record lists %s, which Spiral never installs; nothing was removed."

#endif
