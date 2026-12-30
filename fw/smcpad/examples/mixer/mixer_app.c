#include "smcpad_usb_cfg.h"
#if SMC_MIXER
#include "system/includes.h"
#include "smcpad_rt.h"
#include "smcmixer_hw.h"
#include "mixer_app.h"

#define SHIFT_HELD()    smcmixer_button(SMCMIXER_BTN_SHIFT)

static u8 sysex_buf[64];
static u8 sysex_len;

static void usbmidi_send3(u8 status, u8 d1, u8 d2)
{
    u8 pkt[4];
    u8 cin = (status >> 4) & 0x0F;

    pkt[0] = cin;   /* Cable 0 + Code Index Number */
    pkt[1] = status;
    pkt[2] = d1 & 0x7F;
    pkt[3] = d2 & 0x7F;
    smcpad_usbmidi_write(pkt);
}

static void handle_sysex(void)
{
    /* Bootloader trigger: F0 7D 4D 70 F7 */
    if (sysex_len >= 5 &&
        sysex_buf[0] == 0xF0 && sysex_buf[1] == 0x7D &&
        sysex_buf[2] == 0x4D && sysex_buf[3] == 0x70) {
        smcpad_enter_bootloader();
    }

    /* Bulk LED update: F0 7D 4C <8x 7-bit masks> F7 */
    if (sysex_len >= 12 &&
        sysex_buf[0] == 0xF0 && sysex_buf[1] == 0x7D && sysex_buf[2] == 0x4C) {
        for (int led = 0; led < SMCMIXER_NUM_LEDS; led++) {
            int byte_idx = 3 + (led / 7);
            int bit_idx  = led % 7;
            int on       = (sysex_buf[byte_idx] >> bit_idx) & 1;
            smcmixer_led_set(led, on ? 15 : 0);}} if (sysex_len >= 31 && sysex_buf[0] == 0xF0 && sysex_buf[1] == 0x7D && sysex_buf[2] == 0x4E) { for (int i = 0; i < 27; i++) smcmixer_led_set(i, sysex_buf[3 + i] & 0x0F); } if (sysex_len >= 30 && sysex_buf[0] == 0xF0 && sysex_buf[1] == 0x7D && sysex_buf[2] == 0x4F) { for (int i = 0; i < 26; i++) smcmixer_led_set(27 + i, sysex_buf[3 + i] & 0x0F); } }

static void handle_usbmidi_in(const u8 pkt[4])
{
    u8 cin    = pkt[0] & 0x0F;
    u8 status = pkt[1];
    u8 type   = status & 0xF0;

    /* Single LED control via Note On (0x90) / Note Off (0x80) */
    if (cin == 0x09 && type == 0x90) {
        u8 led = pkt[2] & 0x7F;
        u8 vel = pkt[3] & 0x7F;
        if (led < SMCMIXER_NUM_LEDS) {
            smcmixer_led_set(led, vel == 0 ? 0 : ((vel >> 3) == 0 ? 1 : (vel >> 3)));
        }
        return;
    }
    if (cin == 0x08 && type == 0x80) {
        u8 led = pkt[2] & 0x7F;
        if (led < SMCMIXER_NUM_LEDS) {
            smcmixer_led_set(led, 0);
        }
        return;
    }

    /* SysEx assembly (CIN 4 = start/continue, 5/6/7 = end with 1/2/3 bytes) */
    if (cin == 0x04 || cin == 0x05 || cin == 0x06 || cin == 0x07) {
        u8 n = (cin == 0x04) ? 3 : (cin - 0x04);
        if (pkt[1] == 0xF0) {
            sysex_len = 0;
        }
        for (u8 i = 0; i < n && sysex_len < sizeof(sysex_buf); i++) {
            sysex_buf[sysex_len++] = pkt[1 + i];
        }
        if (cin != 0x04) {
            handle_sysex();
            sysex_len = 0;
        }
    }
}

void mixer_config_changed(void)
{
    /* Unused in minimal bridge mode, kept for linker compatibility */
}

void mixer_app_run(void)
{
    smcmixer_event_t ev;
    u8 pkt[4];
    u32 boot_combo_since = 0;

    smcmixer_hw_begin();

    for (;;) {
        int dirty = 0;

        while (smcmixer_event_get(&ev)) {
            switch (ev.type) {
            case SMCMIXER_EV_BUTTON_DOWN:
                usbmidi_send3(0x90, ev.index, 127);
                dirty = 1;
                break;

            case SMCMIXER_EV_BUTTON_UP:
                usbmidi_send3(0x80, ev.index, 0);
                dirty = 1;
                break;

            case SMCMIXER_EV_ENCODER: {
                int val = 64 + ev.value;
                if (val < 0) val = 0;
                if (val > 127) val = 127;
                usbmidi_send3(0xB0, 16 + ev.index, (u8)val);
                dirty = 1;
                break;
            }

            case SMCMIXER_EV_FADER: {
                /* 10-bit (0..1023) -> 14-bit Pitch Bend (0..16368) on channel 1..8 */
                uint16_t val14 = ((uint16_t)ev.value & 0x03FFu) << 4;
                u8 lsb = val14 & 0x7F;
                u8 msb = (val14 >> 7) & 0x7F;
                usbmidi_send3(0xE0 | (ev.index & 0x07), lsb, msb);
                dirty = 1;
                break;
            }
            }
        }

        while (smcpad_usbmidi_read(pkt)) {
            handle_usbmidi_in(pkt);
        }

        /* Emergency Bootloader Combo: Shift + Bluetooth + Play held for 2s */
        if (SHIFT_HELD() &&
            smcmixer_button(SMCMIXER_BTN_BLUETOOTH) &&
            smcmixer_button(SMCMIXER_BTN_PLAY)) {
            u32 now = smcpad_millis();
            if (!boot_combo_since) {
                boot_combo_since = now ? now : 1;
            } else if (now - boot_combo_since > 2000) {
                smcpad_enter_bootloader();
            }
        } else {
            boot_combo_since = 0;
        }

        if (dirty) {
            smcpad_usbmidi_flush();
        }
        smcpad_yield();
    }
}

#endif /* SMC_MIXER */
