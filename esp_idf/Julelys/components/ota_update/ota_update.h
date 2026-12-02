#ifndef OTA_UPDATE_H
#define OTA_UPDATE_H

/* Firmware update over WiFi.
 *
 *   curl --data-binary @build/julelys.bin http://<board>/update
 *   curl http://<board>/info
 *
 * The image goes into the other app slot and the board restarts into it. A
 * new image must get an IP address within OTA_VERIFY_SECONDS of booting, or it
 * is marked invalid and the board goes back to the previous one (needs
 * CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE). */
#define OTA_VERIFY_SECONDS 120

void startupOtaUpdate();

#endif /* OTA_UPDATE_H */
