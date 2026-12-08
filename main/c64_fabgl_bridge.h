#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define C64_VGA_WIDTH         320
#define C64_VGA_HEIGHT        200
#define C64_AUDIO_SAMPLERATE  22050

/* Hardware initialization (SD SPI, VGADirectController 320x200, PS2Controller, DAC GPIO 25) */
void c64_bridge_init(void);
bool c64_bridge_sd_mounted(void);
const char * c64_bridge_roms_dir(void);

/* Video (4-bit nibble scanline index buffer in internal SRAM -> RGB222 pair LUT in IRAM ISR) */
uint8_t * c64_bridge_line_buffer(int line);
void c64_bridge_commit_line(int line);
void c64_bridge_draw_line(int line, const uint8_t * buf, int width);
void c64_bridge_set_palette(int index, uint8_t r, uint8_t g, uint8_t b);
void c64_bridge_clear_screen(uint8_t color_index);
void c64_bridge_pace_frame(void);

/* PS/2 Input: C64 8x8 matrix + Joystick Port 2 (Arrows + Ctrl) + F12 File Menu */
void c64_bridge_poll_input(void);
bool c64_bridge_menu_is_open(void);
void c64_bridge_set_menu_open(bool open);
uint16_t c64_bridge_read_joystick_mask(void);
const uint8_t * c64_bridge_get_kbd_matrix_pa_to_pb(void);
bool c64_bridge_consume_restore_nmi(void);
bool c64_bridge_consume_cold_reset(void);
void c64_bridge_service_state_ops(void);

/* PRG / D64 Loader & Kernal LOAD hook */
const char * c64_bridge_selected_file(void);
int c64_bridge_kernal_load(const char * req_name,
                           uint8_t      req_len,
                           uint8_t      secondary_addr,
                           uint16_t     req_load_addr,
                           bool         verify_only,
                           uint8_t *    ram64k,
                           uint16_t *   out_load_addr,
                           uint16_t *   out_end_addr);
int c64_bridge_kernal_save(const char *    req_name,
                           uint8_t         req_len,
                           uint8_t         secondary_addr,
                           uint16_t        start_addr,
                           uint32_t        data_len,
                           const uint8_t * ram64k);
void c64_bridge_check_autoload(uint8_t * ram64k);

/* Virtual 1541 IEC Device 8 serial bus hooks */
void    c64_bridge_iec_reset(void);
void    c64_bridge_iec_listen(uint8_t dev, uint8_t * io_status);
void    c64_bridge_iec_talk(uint8_t dev, uint8_t * io_status);
void    c64_bridge_iec_second(uint8_t cmd, uint8_t * io_status);
void    c64_bridge_iec_tksa(uint8_t cmd, uint8_t * io_status);
void    c64_bridge_iec_ciout(uint8_t byte, uint8_t * io_status);
void    c64_bridge_iec_unlsn(uint8_t * io_status);
void    c64_bridge_iec_untlk(uint8_t * io_status);
uint8_t c64_bridge_iec_acptr(uint8_t * io_status);

/* Audio: mono DAC continuous on GPIO 25 (DAC_CHANNEL_MASK_CH0) at 22050 Hz */
bool c64_bridge_audio_init(uint32_t sample_rate_hz);
void c64_bridge_audio_submit_s16(const int16_t * samples, size_t count);
void c64_bridge_audio_silence(size_t count);
void c64_bridge_audio_stop(void);
void c64_bridge_record_sid_us(uint32_t us);

/* Warp / Turbo Mode control */
bool c64_bridge_is_warp_mode(void);
void c64_bridge_set_warp_mode(bool enabled);

#ifdef __cplusplus
}
#endif
