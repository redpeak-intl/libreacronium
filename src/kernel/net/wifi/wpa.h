/**
 * @file wpa.h
 * @brief Мини-WPA2-PSK: криптография (SHA1/HMAC/PBKDF2/PRF/AES-CCM),
 *        разбор EAPOL-Key и упрощённый supplicant (4-way handshake).
 *
 * Модуль не зависит от драйвера Wi-Fi: драйвер/802.11-стек передают сюда
 * кадры EAPOL-Key, получают кадры ответов и ключи (PTK/GTK) для CCMP.
 */
#ifndef KERNEL_WIFI_WPA_H
#define KERNEL_WIFI_WPA_H

#include <stdint.h>
#include <stddef.h>

#define WPA_PMK_LEN       32
#define WPA_PTK_LEN       48     /* KCK(16) + KEK(16) + TK(16) для CCMP */
#define WPA_KCK_OFF       0
#define WPA_KEK_OFF       16
#define WPA_TK_OFF        32
#define WPA_EAPOL_MAX     512

/* --- Криптографические примитивы --- */
void wpa_sha1(const uint8_t *data, size_t len, uint8_t out[20]);
void wpa_hmac_sha1(const uint8_t *key, size_t key_len,
                   const uint8_t *data, size_t len, uint8_t out[20]);
void wpa_pbkdf2_sha1(const uint8_t *pass, size_t pass_len,
                     const uint8_t *salt, size_t salt_len,
                     uint32_t iterations, uint8_t *out, size_t out_len);

/* PMK из парольной фразы WPA2-PSK (8..63 символа) или 64 hex-символов PSK.
 * Возвращает 0 при успехе, -1 при неверной длине. */
int  wpa_pmk_from_psk(const uint8_t *pass, size_t pass_len,
                      const uint8_t *ssid, size_t ssid_len, uint8_t pmk[32]);

/* PTK (48 байт) из PMK, MAC точек и Nonce'ов. */
void wpa_ptk(const uint8_t pmk[32], const uint8_t aa[6], const uint8_t sa[6],
             const uint8_t anonce[32], const uint8_t snonce[32],
             uint8_t ptk[WPA_PTK_LEN]);

/* MIC EAPOL-Key (HMAC-SHA1-128, поле MIC на смещении 81 считается нулевым). */
int  wpa_eapol_key_mic(const uint8_t kck[16], const uint8_t *frame,
                       size_t len, uint8_t mic[16]);

/* AES-128 (ECB блок) — для тестов и AES Key Wrap. */
void wpa_aes128_block(const uint8_t key[16], const uint8_t in[16],
                      uint8_t out[16], int decrypt);
int  wpa_aes_key_wrap(const uint8_t kek[16], const uint8_t *plain,
                      size_t plain_len, uint8_t *out);
int  wpa_aes_key_unwrap(const uint8_t kek[16], const uint8_t *wrapped,
                        size_t wrapped_len, uint8_t *out);

/* AES-CCM (используется в CCMP): 13-байтовый nonce, 8-байтовый tag. */
int  wpa_ccmp_seal(const uint8_t key[16], const uint8_t nonce[13],
                   const uint8_t *aad, size_t aad_len,
                   const uint8_t *plain, size_t len,
                   uint8_t *cipher, uint8_t tag[8]);
int  wpa_ccmp_open(const uint8_t key[16], const uint8_t nonce[13],
                   const uint8_t *aad, size_t aad_len,
                   const uint8_t *cipher, size_t len,
                   const uint8_t tag[8], uint8_t *plain);

/* --- Мини-supplicant (WPA2-PSK, CCMP) --- */
enum wpa_state {
    WPA_STATE_IDLE = 0,
    WPA_STATE_WAIT_M3,
    WPA_STATE_CONNECTED
};

struct wpa_supplicant {
    uint8_t  sta[6], ap[6];
    uint8_t  pmk[32];
    uint8_t  ptk[WPA_PTK_LEN];
    uint8_t  anonce[32], snonce[32];
    uint8_t  replay[8];
    uint8_t  gtk[32];
    int      gtk_len, gtk_id, gtk_set;
    int      state;
    int      have_snonce;
};

/* Инициализация: вычислить PMK из парольной фразы и SSID. */
int  wpa_supp_init(struct wpa_supplicant *w, const uint8_t sta[6],
                   const uint8_t ap[6], const uint8_t *ssid, int ssid_len,
                   const char *passphrase);
/* Инициализация с готовым PMK (например, из wpa_pmk_from_psk). */
void wpa_supp_init_pmk(struct wpa_supplicant *w, const uint8_t sta[6],
                       const uint8_t ap[6], const uint8_t pmk[32]);
/* Задать SNonce вручную (для тестов); иначе генерируется из таймера/адресов. */
void wpa_supp_set_snonce(struct wpa_supplicant *w, const uint8_t snonce[32]);

/* Обработать EAPOL-Key сообщение 1, сформировать сообщение 2.
 * Возврат: 0 — успех, <0 — ошибка/неподходящий кадр. */
int  wpa_supp_handle_m1(struct wpa_supplicant *w, const uint8_t *eapol,
                        size_t len, uint8_t *out, size_t out_cap,
                        size_t *out_len);
/* Обработать EAPOL-Key сообщение 3, сформировать сообщение 4 и извлечь GTK.
 * Возврат: 0 — успех, <0 — ошибка (в т.ч. неверный MIC). */
int  wpa_supp_handle_m3(struct wpa_supplicant *w, const uint8_t *eapol,
                        size_t len, uint8_t *out, size_t out_cap,
                        size_t *out_len);

/* Встроенная самопроверка (известные тест-векторы). Возврат 0 при успехе. */
int  wpa_selftest(void);

#endif /* KERNEL_WIFI_WPA_H */
