/** @file usb_hid.h @brief USB: UHCI, HID (клавиатура/мышь) и Mass Storage. */
#ifndef USB_HID_H
#define USB_HID_H

/* Синхронно инициализировать UHCI и опросить корневые порты (до rootfs). */
void usb_init(void);

/* Запустить фоновую задачу опроса HID и горячего подключения. */
void usb_hid_start(void);

#endif
