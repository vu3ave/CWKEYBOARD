#define F_CPU 16000000UL
#include <avr/io.h>
#include <avr/interrupt.h>
#include <util/delay.h>
#include <ctype.h>




// Last updated this code 12/12/2026 9 PM for cwkeyboard 1.0  for newer version https://cwkeyboard.blogspot.com/
// CW KEYERVer1.0 for hamradio telegraphy sending using ps/2 keyboard - uses Atmega8  28pin ic
// pin 4 - CLOCK (D+) of ps/2 keyboard  pin 5 - DATA (D-) of ps/2 keyboard
// pin 19 -  digital CW out  pin 17 - audio sidetone out
// pin 1 - RESET - connect 10K resistance from pin1 to +5V (pin7 or pin 20 )
// connect 16 MHz cristal across pin 9 and pin 10
// for future refference contact vu3ave@gmail.com Anish ( vu3ave )





// ===================== CONFIG =====================
#define AUDIO_FREQ 700
volatile uint16_t sidetone_freq = AUDIO_FREQ;

// ===================== EEPROM ADDRESSES (512 Bytes Total on ATmega8) =====================
#define EE_MAGIC_LOC        0
#define EE_WPM_LOC          1
#define EE_FREQ_LO_LOC      2
#define EE_FREQ_HI_LOC      3
#define EE_FW_WPM_LOC       4
#define EE_MAGIC_VAL        0xA6

#define MACRO_SLOTS         4
#define MACRO_MAX_LEN       50
#define MACRO_MAGIC_VAL     0x5A

// Slot 0: F2 (Record) / F3 (Play) -> EEPROM 10..61
// Slot 1: F4 (Record) / F5 (Play) -> EEPROM 70..121
// Slot 2: F6 (Record) / F7 (Play) -> EEPROM 130..181
// Slot 3: F8 (Record) / F9 (Play) -> EEPROM 190..241
const uint16_t ee_macro_magic_loc[MACRO_SLOTS] = { 10, 70, 130, 190 };
const uint16_t ee_macro_str_loc[MACRO_SLOTS]   = { 11, 71, 131, 191 };

// ===================== WPM & FARNSWORTH SPACING =====================
volatile uint8_t WPM = 20;
volatile uint8_t farnsworth_wpm = 20;   // Effective overall speed (<= WPM)
volatile uint16_t cw_dot_time = 60;
volatile uint16_t fw_char_extra = 120;  // Extra ms after character (2 * dot in normal CW)
volatile uint16_t fw_word_extra = 240;  // Extra ms for space (4 * dot in normal CW)

void update_wpm() {
    cw_dot_time = 1200 / WPM;

    if (farnsworth_wpm > WPM) {
        farnsworth_wpm = WPM;
    }

    if (farnsworth_wpm >= WPM) {
        fw_char_extra = cw_dot_time * 2;
        fw_word_extra = cw_dot_time * 4;
    } else {
        uint32_t t_fw = (60000UL / farnsworth_wpm) - (37200UL / WPM);
        uint16_t fw_unit = (uint16_t)(t_fw / 19UL);

        uint16_t char_gap = fw_unit * 3;
        uint16_t word_gap = fw_unit * 7;

        fw_char_extra = (char_gap > cw_dot_time) ? (char_gap - cw_dot_time) : (cw_dot_time * 2);
        fw_word_extra = (word_gap > char_gap) ? (word_gap - char_gap) : (cw_dot_time * 4);
    }
}

// ===================== SIDETONE =====================
volatile uint8_t sidetone_enabled = 1;

// ===================== CW CONTROL =====================
volatile uint8_t cw_paused = 0;
volatile uint8_t mem_busy = 0;
volatile uint8_t rec_slot = 0;   // 0 = idle, 1 = F2, 2 = F4, 3 = F6, 4 = F8

// ===================== MACRO RAM MIRRORS =====================
char macro_ram_buf[MACRO_SLOTS][MACRO_MAX_LEN + 1];
uint8_t macro_has_data[MACRO_SLOTS] = { 0, 0, 0, 0 };

// ===================== CW BUFFER =====================
#define BUF_SIZE 80
volatile char cwBuf[BUF_SIZE];
volatile uint8_t head = 0, tail = 0;

// ===================== CW ENGINE =====================
volatile uint16_t cw_timer = 0;
volatile uint8_t cw_state = 0;
volatile const char *current_morse = 0;
volatile uint8_t morse_pos = 0;

// ===================== BUFFER FUNCTIONS =====================
void cw_put(char c) {
    uint8_t next = (head + 1) % BUF_SIZE;

    cli();
    if (next != tail) {
        cwBuf[head] = c;
        head = next;
    }
    sei();
}

char cw_get() {
    char c = 0;

    cli();
    if (head != tail) {
        c = cwBuf[tail];
        tail = (tail + 1) % BUF_SIZE;
    }
    sei();

    return c;
}

void cw_backspace() {
    cli();
    if (head != tail) {
        head = (head - 1 + BUF_SIZE) % BUF_SIZE;
    }
    sei();
}

void cw_stop_all() {
    cli();

    head = tail;
    cw_state = 0;
    cw_timer = 0;
    current_morse = 0;
    morse_pos = 0;

    PORTB &= ~(1 << PB5);
    TCCR2 &= ~(1 << COM20);

    sei();
}

// ===================== MEMORY SEND =====================
void cw_put_string(const char *s) {
    mem_busy = 1;

    cw_put(' ');   // clean gap

    while (*s) {
        cw_put(*s++);
    }

    mem_busy = 0;
}

// ===================== MORSE =====================
const char *morse_table[36] = {
    ".-", "-...", "-.-.", "-..", ".", "..-.", "--.", "....", "..",
    ".---", "-.-", ".-..", "--", "-.", "---", ".--.", "--.-", ".-.",
    "...", "-", "..-", "...-", ".--", "-..-", "-.--", "--..",
    "-----", ".----", "..---", "...--", "....-", ".....",
    "-....", "--...", "---..", "----."
};

const char* getMorse(char c) {
    if (c >= 'A' && c <= 'Z') return morse_table[c - 'A'];
    if (c >= '0' && c <= '9') return morse_table[c - '0' + 26];

    switch(c) {
        case '.': return ".-.-.-";
        case ',': return "--..--";
        case '?': return "..--..";
        case '=': return "-...-";
        case '/': return "-..-.";
    }
    return NULL;
}
// ===================== AUDIO =====================
void tone_on() {
    if (sidetone_enabled)
        TCCR2 |= (1 << COM20);
}

void tone_off() {
    TCCR2 &= ~(1 << COM20);
    PORTB &= ~(1 << PB3);
}

void beep(uint16_t freq, uint16_t duration_ms) {
    if (!sidetone_enabled) return;

    OCR2 = (F_CPU / (2 * 8 * freq)) - 1;

    TCCR2 |= (1 << COM20);
    for (uint16_t i = 0; i < duration_ms; i++) {
        _delay_ms(1);
    }
    TCCR2 &= ~(1 << COM20);

    OCR2 = (F_CPU / (2 * 8 * sidetone_freq)) - 1;
}

void beep_uptone_3() {
    beep(800, 90);
    _delay_ms(20);
    beep(750, 90);
    _delay_ms(20);
    beep(700, 60);
}

void beep_downtone_3() {
    beep(800, 90);
    _delay_ms(20);
    beep(750, 90);
    _delay_ms(20);
    beep(700, 100);
}

// ===================== HARDWARE EEPROM (ATmega8) =====================
void ee_write_raw(uint16_t addr, uint8_t data) {
    while (EECR & (1 << EEWE));
    EEAR = addr;
    EEDR = data;
    EECR |= (1 << EEMWE);
    EECR |= (1 << EEWE);
}

uint8_t ee_read_raw(uint16_t addr) {
    while (EECR & (1 << EEWE));
    EEAR = addr;
    EECR |= (1 << EERE);
    return EEDR;
}

void eeprom_save_settings() {
    cli();
    ee_write_raw(EE_WPM_LOC, WPM);
    ee_write_raw(EE_FREQ_LO_LOC, (uint8_t)(sidetone_freq & 0xFF));
    ee_write_raw(EE_FREQ_HI_LOC, (uint8_t)(sidetone_freq >> 8));
    ee_write_raw(EE_FW_WPM_LOC, farnsworth_wpm);
    ee_write_raw(EE_MAGIC_LOC, EE_MAGIC_VAL);
    sei();
}

void eeprom_load_settings() {
    if (ee_read_raw(EE_MAGIC_LOC) == EE_MAGIC_VAL) {
        uint8_t saved_wpm = ee_read_raw(EE_WPM_LOC);
        uint16_t saved_freq = (uint16_t)ee_read_raw(EE_FREQ_LO_LOC) |
                              ((uint16_t)ee_read_raw(EE_FREQ_HI_LOC) << 8);
        uint8_t saved_fw_wpm = ee_read_raw(EE_FW_WPM_LOC);

        if (saved_wpm >= 5 && saved_wpm <= 40) {
            WPM = saved_wpm;
        }
        if (saved_freq >= 500 && saved_freq <= 1200) {
            sidetone_freq = saved_freq;
        }
        if (saved_fw_wpm >= 5 && saved_fw_wpm <= WPM) {
            farnsworth_wpm = saved_fw_wpm;
        } else {
            farnsworth_wpm = WPM;
        }
    }

    for (uint8_t slot = 0; slot < MACRO_SLOTS; slot++) {
        if (ee_read_raw(ee_macro_magic_loc[slot]) == MACRO_MAGIC_VAL) {
            uint16_t base = ee_macro_str_loc[slot];
            for (uint8_t i = 0; i <= MACRO_MAX_LEN; i++) {
                char c = (char)ee_read_raw(base + i);
                macro_ram_buf[slot][i] = c;
                if (c == '\0') break;
            }
            macro_ram_buf[slot][MACRO_MAX_LEN] = '\0';
            macro_has_data[slot] = 1;
        }
    }
}

void eeprom_save_macro(uint8_t slot, const char *str) {
    if (slot >= MACRO_SLOTS) return;
    uint16_t base = ee_macro_str_loc[slot];

    cli();
    for (uint8_t i = 0; i <= MACRO_MAX_LEN; i++) {
        macro_ram_buf[slot][i] = str[i];
        ee_write_raw(base + i, (uint8_t)str[i]);
        if (str[i] == '\0') break;
    }
    macro_ram_buf[slot][MACRO_MAX_LEN] = '\0';
    ee_write_raw(ee_macro_magic_loc[slot], MACRO_MAGIC_VAL);
    macro_has_data[slot] = 1;
    sei();
}

void cw_play_eeprom_macro(uint8_t slot) {
    if (slot >= MACRO_SLOTS || !macro_has_data[slot] || macro_ram_buf[slot][0] == '\0') {
        return;
    }

    _delay_ms(60);
    cw_put_string(macro_ram_buf[slot]);
}

// ===================== CW ENGINE (WITH FARNSWORTH GAPS) =====================
ISR(TIMER1_COMPA_vect) {

    if (cw_paused || rec_slot != 0) {
        PORTB &= ~(1 << PB5);
        tone_off();
        return;
    }

    if (cw_timer) {
        cw_timer--;
        return;
    }

    switch (cw_state) {

        case 0: {
            char c = cw_get();
            if (!c) return;

            c = toupper(c);
            current_morse = getMorse(c);
            morse_pos = 0;

            if (!current_morse) {
                cw_timer = fw_word_extra;
                return;
            }

            cw_state = 1;
        } break;

        case 1: {
            char s = current_morse[morse_pos++];
            if (!s) {
                cw_state = 3;
                cw_timer = fw_char_extra;
                return;
            }

            PORTB |= (1 << PB5);
            tone_on();

            if (s == '.') cw_timer = cw_dot_time;
            else          cw_timer = cw_dot_time * 3;

            cw_state = 2;
        } break;

        case 2:
            PORTB &= ~(1 << PB5);
            tone_off();
            cw_timer = cw_dot_time;
            cw_state = 1;
            break;

        case 3:
            cw_state = 0;
            break;
    }
}

// ===================== PS/2 =====================
volatile uint8_t bitcount = 0;
volatile uint8_t incoming = 0;
volatile uint8_t ps2_byte = 0;
volatile uint8_t ps2_ready = 0;

ISR(INT0_vect) {
    uint8_t data = (PIND & (1 << PD3)) ? 1 : 0;

    if (bitcount >= 1 && bitcount <= 8) {
        incoming >>= 1;
        if (data) incoming |= 0x80;
    }

    bitcount++;

    if (bitcount == 11) {
        ps2_byte = incoming;
        ps2_ready = 1;
        bitcount = 0;
    }
}

// ===================== SCANCODE MAP =====================
char ps2_to_ascii(uint8_t code) {
    switch(code) {
        case 0x1C: return 'A'; case 0x32: return 'B';
        case 0x21: return 'C'; case 0x23: return 'D';
        case 0x24: return 'E'; case 0x2B: return 'F';
        case 0x34: return 'G'; case 0x33: return 'H';
        case 0x43: return 'I'; case 0x3B: return 'J';
        case 0x42: return 'K'; case 0x4B: return 'L';
        case 0x3A: return 'M'; case 0x31: return 'N';
        case 0x44: return 'O'; case 0x4D: return 'P';
        case 0x15: return 'Q'; case 0x2D: return 'R';
        case 0x1B: return 'S'; case 0x2C: return 'T';
        case 0x3C: return 'U'; case 0x2A: return 'V';
        case 0x1D: return 'W'; case 0x22: return 'X';
        case 0x35: return 'Y'; case 0x1A: return 'Z';

        case 0x45: return '0'; case 0x16: return '1';
        case 0x1E: return '2'; case 0x26: return '3';
        case 0x25: return '4'; case 0x2E: return '5';
        case 0x36: return '6'; case 0x3D: return '7';
        case 0x3E: return '8'; case 0x46: return '9';

        case 0x29: return ' ';
        case 0x49: return '.';
        case 0x41: return ',';
        case 0x4A: return '?';
        case 0x55: return '=';
        case 0x5D: return '/';
    }
    return 0;
}
// ===================== INIT =====================
void timers_init() {
    DDRB |= (1 << PB3);

    TCCR2 = (1 << WGM21) | (1 << CS21);
    OCR2 = (F_CPU / (2 * 8 * sidetone_freq)) - 1;

    TCCR1B = (1 << WGM12) | (1 << CS11) | (1 << CS10);
    OCR1A = 250;
    TIMSK |= (1 << OCIE1A);
}

void ps2_init() {
    DDRD &= ~((1 << PD2) | (1 << PD3));
    PORTD |= (1 << PD2) | (1 << PD3);

    MCUCR |= (1 << ISC01);
    GICR |= (1 << INT0);
}

// ===================== MAIN =====================
int main(void) {
    DDRB |= (1 << PB5);

    eeprom_load_settings();
    timers_init();
    ps2_init();
    update_wpm();
    sei();

    uint8_t break_code = 0;
    uint8_t extended = 0;

    // Key hold & post-save double-click locks for F1 and F2/F3, F4/F5, F6/F7, F8/F9
    uint8_t f1_key_held = 0;
    uint8_t rec_key_held[MACRO_SLOTS]  = { 0, 0, 0, 0 };
    uint8_t play_key_held[MACRO_SLOTS] = { 0, 0, 0, 0 };
    uint8_t rec_armed[MACRO_SLOTS]     = { 1, 1, 1, 1 };

    char rec_buf[MACRO_MAX_LEN + 1];
    uint8_t rec_idx = 0;

    while (1) {
        if (ps2_ready) {
            ps2_ready = 0;

            if (ps2_byte == 0xE0) { extended = 1; continue; }
            if (ps2_byte == 0xF0) { break_code = 1; continue; }

            if (break_code) {
                if (!extended) {
                    if (ps2_byte == 0x05) f1_key_held      = 0; // F1 released
                    if (ps2_byte == 0x06) rec_key_held[0]  = 0; // F2 released
                    if (ps2_byte == 0x04) play_key_held[0] = 0; // F3 released
                    if (ps2_byte == 0x0C) rec_key_held[1]  = 0; // F4 released
                    if (ps2_byte == 0x03) play_key_held[1] = 0; // F5 released
                    if (ps2_byte == 0x0B) rec_key_held[2]  = 0; // F6 released
                    if (ps2_byte == 0x83) play_key_held[2] = 0; // F7 released
                    if (ps2_byte == 0x0A) rec_key_held[3]  = 0; // F8 released
                    if (ps2_byte == 0x01) play_key_held[3] = 0; // F9 released
                }
                break_code = 0;
                extended = 0;
                continue;
            }

            // ===== CHECK RECORD KEYS: F2 (0x06), F4 (0x0C), F6 (0x0B), F8 (0x0A) =====
            uint8_t target_rec = 0;
            if (!extended) {
                if (ps2_byte == 0x06) target_rec = 1;      // F2 -> Slot 0
                else if (ps2_byte == 0x0C) target_rec = 2; // F4 -> Slot 1
                else if (ps2_byte == 0x0B) target_rec = 3; // F6 -> Slot 2
                else if (ps2_byte == 0x0A) target_rec = 4; // F8 -> Slot 3
            }

            if (target_rec != 0) {
                uint8_t idx = target_rec - 1;
                if (rec_key_held[idx] || !rec_armed[idx]) {
                    continue;
                }
                rec_key_held[idx] = 1;

                if (rec_slot == 0) {
                    cw_stop_all();
                    rec_slot = target_rec;
                    rec_idx = 0;
                    beep_uptone_3();
                } else if (rec_slot == target_rec && rec_idx > 0) {
                    rec_buf[rec_idx] = '\0';
                    eeprom_save_macro(idx, rec_buf);
                    rec_slot = 0;
                    rec_armed[idx] = 0;
                    beep_downtone_3();
                }
                continue;
            }

            // Any other key press re-arms F2, F4, F6, and F8
            rec_armed[0] = 1;
            rec_armed[1] = 1;
            rec_armed[2] = 1;
            rec_armed[3] = 1;

            // ===== CAPTURE KEYS WHILE F2, F4, F6, OR F8 IS RECORDING =====
            if (rec_slot != 0) {
                if (extended) {
                    extended = 0;
                    continue;
                }

                if (ps2_byte == 0x66) {
                    if (rec_idx > 0) {
                        rec_idx--;
                        beep(800, 30);
                    }
                    continue;
                }

                if (ps2_byte == 0x07) {
                    rec_slot = 0;
                    rec_idx = 0;
                    beep(800, 80);
                    continue;
                }

                char c = ps2_to_ascii(ps2_byte);
                if (c) {
                    if (rec_idx < MACRO_MAX_LEN) {
                        rec_buf[rec_idx++] = c;
                        beep(sidetone_freq, 25);
                    } else {
                        beep(800, 60);
                    }
                }
                continue;
            }

            // ===== PLAYBACK EEPROM MACROS: F3 (0x04), F5 (0x03), F7 (0x83), F9 (0x01) =====
            if (!extended) {
                uint8_t target_play = 0;
                if (ps2_byte == 0x04) target_play = 1;      // F3 -> Slot 0
                else if (ps2_byte == 0x03) target_play = 2; // F5 -> Slot 1
                else if (ps2_byte == 0x83) target_play = 3; // F7 -> Slot 2
                else if (ps2_byte == 0x01) target_play = 4; // F9 -> Slot 3

                if (target_play != 0) {
                    uint8_t idx = target_play - 1;
                    if (play_key_held[idx] || mem_busy || head != tail || cw_state != 0) {
                        continue;
                    }
                    play_key_held[idx] = 1;
                    cw_play_eeprom_macro(idx);
                    continue;
                }

                // ===== FARNSWORTH SPACING CONTROLS =====
                // '[' (0x54): Wider spacing (decrease farnsworth_wpm down to 5)
                if (ps2_byte == 0x54) {
                    if (farnsworth_wpm > 5) farnsworth_wpm--;
                    update_wpm();
                    beep(700, 40);
                    continue;
                }

                // ']' (0x5B): Tighter spacing (increase farnsworth_wpm up to WPM)
                if (ps2_byte == 0x5B) {
                    if (farnsworth_wpm < WPM) farnsworth_wpm++;
                    update_wpm();
                    beep(800, 40);
                    continue;
                }

                // Tab (0x0D): Reset Farnsworth spacing back to normal (farnsworth_wpm = WPM)
                if (ps2_byte == 0x0D) {
                    farnsworth_wpm = WPM;
                    update_wpm();
                    beep(800, 35);
                    _delay_ms(25);
                    beep(800, 35);
                    continue;
                }
            }

            // ===== ESC: SIDETONE TOGGLE =====
            if (ps2_byte == 0x76) {
                sidetone_enabled ^= 1;

                if (sidetone_enabled) {
                    beep(800, 60);
                } else {
                    OCR2 = (F_CPU / (2 * 8 * 400)) - 1;
                    TCCR2 |= (1 << COM20);
                    _delay_ms(30);
                    TCCR2 &= ~(1 << COM20);
                    OCR2 = (F_CPU / (2 * 8 * sidetone_freq)) - 1;
                }
                continue;
            }

            // ===== BUILT-IN CQ MACRO (F1) WITH DOUBLE-CLICK & OVERLAP GUARD =====
            if (ps2_byte == 0x05 && !extended) {
                if (f1_key_held || mem_busy || head != tail || cw_state != 0) {
                    continue;
                }
                f1_key_held = 1;
                cw_put_string(" UR RST 599 599 ");
                continue;
            }

            // ===== F10: SAVE WPM, FARNSWORTH WPM & SIDETONE TO EEPROM =====
            if (ps2_byte == 0x09) {
                eeprom_save_settings();
                beep(800, 90);
                _delay_ms(40);
                beep(850, 90);
                continue;
            }

            if (ps2_byte == 0x66) {
                cw_backspace();
                beep(800, 30);
                continue;
            }

            if (ps2_byte == 0x78) {
                cw_paused ^= 1;
                beep(cw_paused ? 500 : 500, 60);
                continue;
            }

            if (ps2_byte == 0x07) {
                cw_stop_all();
                beep(600, 80);
                continue;
            }

            if (extended) {
                extended = 0;

                // Page Up (0x7D) or Up Arrow (0x75): Increase Character WPM
                if (ps2_byte == 0x7D || ps2_byte == 0x75) {
                    uint8_t was_normal = (farnsworth_wpm == WPM);
                    if (WPM < 40) WPM++;
                    if (was_normal) farnsworth_wpm = WPM;
                    update_wpm();
                    beep(800, 40);
                    continue;
                }

                // Page Down (0x7A) or Down Arrow (0x72): Decrease Character WPM
                if (ps2_byte == 0x7A || ps2_byte == 0x72) {
                    if (WPM > 5) WPM--;
                    if (farnsworth_wpm > WPM) farnsworth_wpm = WPM;
                    update_wpm();
                    beep(700, 40);
                    continue;
                }

                // Right Arrow (0x74) or Delete (0x71) or Home (0x6C): Increase Sidetone by 2 Hz
                if (ps2_byte == 0x74 || ps2_byte == 0x71 || ps2_byte == 0x6C) {
                    if (sidetone_freq + 3 <= 1200) sidetone_freq += 2;
                    else sidetone_freq = 1200;
                    OCR2 = (F_CPU / (2 * 8 * sidetone_freq)) - 1;
                    beep(sidetone_freq, 40);
                    continue;
                }

                // Left Arrow (0x6B) or Insert (0x70) or End (0x69): Decrease Sidetone by 2 Hz
                if (ps2_byte == 0x6B || ps2_byte == 0x70 || ps2_byte == 0x69) {
                    if (sidetone_freq >= 502) sidetone_freq -= 2;
                    else sidetone_freq = 500;
                    OCR2 = (F_CPU / (2 * 8 * sidetone_freq)) - 1;
                    beep(sidetone_freq, 40);
                    continue;
                }
            }

            char c = ps2_to_ascii(ps2_byte);
            if (c) cw_put(c);
        }
    }
}
