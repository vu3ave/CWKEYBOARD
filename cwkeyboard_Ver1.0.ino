#define F_CPU 16000000UL

#include <avr/io.h>
#include <avr/interrupt.h>
#include <avr/eeprom.h>
#include <util/delay.h>
#include <ctype.h>
#include <string.h>

// CW KEYERVer1.0 for hamradio telegraphy sending using ps/2 keyboard - uses Atmega8  28pin ic
// pin 4 - CLOCK (D+) of ps/2 keyboard  pin 5 - DATA (D-) of ps/2 keyboard
// pin 19 -  digital CW out  pin 17 - audio sidetone out
// pin 1 - RESET - connect 10K resistance from pin1 to +5V (pin7 or pin 20 )
// connect 16 MHz cristal across pin 9 and pin 10
// 18.10.2026 for future refference contact vu3ave@gmail.com Anish ( vu3ave )

// ===================== CONFIG =====================
#define AUDIO_FREQ 700

volatile uint16_t sidetone_freq = AUDIO_FREQ;

// ===================== EEPROM SETTINGS =====================
uint8_t EEMEM saved_wpm_eeprom = 0xFF;
uint16_t EEMEM saved_sidetone_eeprom = 0xFFFF;

// ===================== EEPROM DYNAMIC MACRO STORAGE =====================
#define MSG_SIZE 31 // 30 characters + '\0'

// Allocate distinct EEPROM blocks for each macro key group
char EEMEM saved_f8_message[MSG_SIZE];
char EEMEM saved_f4_message[MSG_SIZE];
char EEMEM saved_f6_message[MSG_SIZE];

// Dynamic buffers for recording states
volatile uint8_t recording_mode = 0; // 0=Normal, 8=F8, 4=F4, 6=F6
char record_buffer[MSG_SIZE];
uint8_t record_length = 0;

// ===================== WPM =====================
volatile uint8_t WPM = 20;
volatile uint16_t cw_dot_time = 60;

void update_wpm() {
    cw_dot_time = 1200 / WPM;
}

// ===================== SIDETONE =====================
volatile uint8_t sidetone_enabled = 1;

// ===================== CW CONTROL =====================
volatile uint8_t mem_busy = 0;
volatile uint8_t cw_paused = 0;

// ===================== CW BUFFER =====================
#define BUF_SIZE 64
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
    mem_busy = 0;
    sei();
}

// ===================== EEPROM SETTINGS ROUTINES =====================
void save_settings() {
    eeprom_update_byte(&saved_wpm_eeprom, WPM);
    eeprom_update_word(&saved_sidetone_eeprom, sidetone_freq);
}

void load_settings() {
    uint8_t stored_wpm = eeprom_read_byte(&saved_wpm_eeprom);
    uint16_t stored_freq = eeprom_read_word(&saved_sidetone_eeprom);

    if (stored_wpm >= 5 && stored_wpm <= 40) WPM = stored_wpm;
    else WPM = 20;

    if (stored_freq >= 200 && stored_freq <= 1400) sidetone_freq = stored_freq;
    else sidetone_freq = AUDIO_FREQ;

    update_wpm();
}

// ===================== MACRO ROUTINES FOR EEPROM =====================
void save_macro_message(uint8_t mode) {
    record_buffer[record_length] = '\0';
    void* target_eeprom = (void*)saved_f8_message;
    if (mode == 4) target_eeprom = (void*)saved_f4_message;
    else if (mode == 6) target_eeprom = (void*)saved_f6_message;

    eeprom_update_block((const void *)record_buffer, target_eeprom, record_length + 1);
}

void load_macro_message(uint8_t key, char *destination) {
    const void* target_eeprom = (const void*)saved_f8_message;
    if (key == 5) target_eeprom = (const void*)saved_f4_message;
    else if (key == 7) target_eeprom = (const void*)saved_f6_message;

    eeprom_read_block((void *)destination, target_eeprom, MSG_SIZE);
    destination[MSG_SIZE - 1] = '\0';
}

// ===================== MEMORY SEND =====================
void cw_put_string(const char *s) {
    mem_busy = 1;
    cw_put(' ');
    while (*s) {
        cw_put(*s++);
    }
    mem_busy = 0;
}

// ===================== MORSE TRANSLATION =====================
const char *morse_table[] = {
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
    return 0;
}

// ===================== AUDIO FUNCTIONS =====================
void tone_on() {
    if (sidetone_enabled) TCCR2 |= (1 << COM20);
}

void tone_off() {
    TCCR2 &= ~(1 << COM20);
    PORTB &= ~(1 << PB3);
}

void beep(uint16_t freq, uint16_t duration_ms) {
    if (!sidetone_enabled) return;
    OCR2 = (F_CPU / (2UL * 8 * freq)) - 1;
    TCCR2 |= (1 << COM20);
    for (uint16_t i = 0; i < duration_ms; i++) {
        _delay_ms(1);
    }
    TCCR2 &= ~(1 << COM20);
    OCR2 = (F_CPU / (2UL * 8 * sidetone_freq)) - 1;
}










 // ===================== STARTUP OK MORSE TONE =====================
// Plays "OK" (--- -.-) through the buzzer only.
// Does NOT activate CW transmitter output PB5.

void startup_ok_tone(void)
{
    uint16_t dot = cw_dot_time;

    // If sidetone is muted, do not play the startup tone.
    if (!sidetone_enabled) return;

    // Letter O: ---
    for (uint8_t i = 0; i < 3; i++) {
        tone_on();
        for (uint16_t j = 0; j < dot * 3; j++) {
            _delay_ms(1);
        }
        tone_off();

        // One-dot gap between elements
        if (i < 2) {
            for (uint16_t j = 0; j < dot; j++) {
                _delay_ms(1);
            }
        }
    }

    // Complete the three-dot gap between O and K.
    // The final dash already had no trailing gap.
    for (uint16_t j = 0; j < dot * 3; j++) {
        _delay_ms(1);
    }

    // Letter K: -.-
    // Dash
    tone_on();
    for (uint16_t j = 0; j < dot * 3; j++) {
        _delay_ms(1);
    }
    tone_off();

    for (uint16_t j = 0; j < dot; j++) {
        _delay_ms(1);
    }

    // Dot
    tone_on();
    for (uint16_t j = 0; j < dot; j++) {
        _delay_ms(1);
    }
    tone_off();

    for (uint16_t j = 0; j < dot; j++) {
        _delay_ms(1);
    }

    // Dash
    tone_on();
    for (uint16_t j = 0; j < dot * 3; j++) {
        _delay_ms(1);
    }
    tone_off();
}























// ===================== ENGINE TIMER ISR =====================
ISR(TIMER1_COMPA_vect) {
    if (cw_paused) {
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
                cw_timer = cw_dot_time * 4;
                return;
            }
            cw_state = 1;
        } break;
        case 1: {
            char s = current_morse[morse_pos++];
            if (!s) {
                cw_state = 3;
                cw_timer = cw_dot_time * 2;
                return;
            }
            
            // Only toggle physical transmitter Pin 19 if no active recording session is live
            if (!recording_mode) {
                PORTB |= (1 << PB5);
            }
            tone_on();
            
            if (s == '.') cw_timer = cw_dot_time;
            else cw_timer = cw_dot_time * 3;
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

// ===================== PS/2 CLOCK ISR =====================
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
        case 0x1C: return 'A'; case 0x32: return 'B'; case 0x21: return 'C'; case 0x23: return 'D';
        case 0x24: return 'E'; case 0x2B: return 'F'; case 0x34: return 'G'; case 0x33: return 'H';
        case 0x43: return 'I'; case 0x3B: return 'J'; case 0x42: return 'K'; case 0x4B: return 'L';
        case 0x3A: return 'M'; case 0x31: return 'N'; case 0x44: return 'O'; case 0x4D: return 'P';
        case 0x15: return 'Q'; case 0x2D: return 'R'; case 0x1B: return 'S'; case 0x2C: return 'T';
        case 0x3C: return 'U'; case 0x2A: return 'V'; case 0x1D: return 'W'; case 0x22: return 'X';
        case 0x35: return 'Y'; case 0x1A: return 'Z';
        case 0x45: return '0'; case 0x16: return '1'; case 0x1E: return '2'; case 0x26: return '3';
        case 0x25: return '4'; case 0x2E: return '5'; case 0x36: return '6'; case 0x3D: return '7';
        case 0x3E: return '8'; case 0x46: return '9';
        case 0x29: return ' '; case 0x49: return '.'; case 0x41: return ','; case 0x4A: return '?';
        case 0x55: return '='; case 0x5D: return '/';
    }
    return 0;
}





// ===================== INIT PROCEDURES =====================
void timers_init() {
    DDRB |= (1 << PB3);
    TCCR2 = (1 << WGM21) | (1 << CS21);
    OCR2 = (F_CPU / (2UL * 8 * sidetone_freq)) - 1;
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

// ===================== MAIN EXECUTION LOOP =====================
int main(void) {
    DDRB |= (1 << PB5);

    load_settings();
    timers_init();
    ps2_init();
    sei();

// Introductory "OK" Morse tone through buzzer only
startup_ok_tone();



    uint8_t break_code = 0;
    uint8_t extended = 0;

    while (1) {
        if (ps2_ready) {
            ps2_ready = 0;

            if (ps2_byte == 0xE0) { extended = 1; continue; }
            if (ps2_byte == 0xF0) { break_code = 1; continue; }
            if (break_code) {
                break_code = 0;
                extended = 0;
                continue;
            }

            // ===== F4: CHANNEL 2 RECORDING (SILENT TX) =====
            if (ps2_byte == 0x0C && !extended) {
                if (recording_mode == 0) {
                    recording_mode = 4;
                    record_length = 0;
                    record_buffer[0] = '\0';
                    beep(1000, 60);
                } else if (recording_mode == 4) {
                    save_macro_message(4);
                    recording_mode = 0;
                    mem_busy = 0;
                    _delay_ms(50);
                    beep(1400, 100);
                }
                continue;
            }

            // ===== F5: CHANNEL 2 PLAYBACK =====
            if (ps2_byte == 0x03 && !extended) {
                if (!mem_busy && !recording_mode) {
                    char playback[MSG_SIZE];
                    load_macro_message(5, playback);
                    if (playback[0] != '\0' && (uint8_t)playback[0] != 0xFF) {
                        cw_put_string(playback);
                    } else {
                        beep(400, 120);
                    }
                }
                continue;
            }

            // ===== F6: CHANNEL 3 RECORDING (SILENT TX) =====
            if (ps2_byte == 0x0B && !extended) {
                if (recording_mode == 0) {
                    recording_mode = 6;
                    record_length = 0;
                    record_buffer[0] = '\0';
                    beep(1000, 60);
                } else if (recording_mode == 6) {
                    save_macro_message(6);
                    recording_mode = 0;
                    mem_busy = 0;
                    _delay_ms(50);
                    beep(1400, 100);
                }
                continue;
            }

            // ===== F7: CHANNEL 3 PLAYBACK =====
            if (ps2_byte == 0x83 && !extended) { // F7 Make code is 0x83
                if (!mem_busy && !recording_mode) {
                    char playback[MSG_SIZE];
                    load_macro_message(7, playback);
                    if (playback[0] != '\0' && (uint8_t)playback[0] != 0xFF) {
                        cw_put_string(playback);
                    } else {
                        beep(400, 120);
                    }
                }
                continue;
            }

            // ===== F8: CHANNEL 1 RECORDING (SILENT TX) =====
            if (ps2_byte == 0x0A && !extended) {
                if (recording_mode == 0) {
                    recording_mode = 8;
                    record_length = 0;
                    record_buffer[0] = '\0';
                    beep(1000, 60);
                } else if (recording_mode == 8) {
                    save_macro_message(8);
                    recording_mode = 0;
                    mem_busy = 0;
                    _delay_ms(50);
                    beep(1400, 100);
                }
                continue;
            }

            // ===== F9: CHANNEL 1 PLAYBACK =====
            if (ps2_byte == 0x01 && !extended) {
                if (!mem_busy && !recording_mode) {
                    char playback[MSG_SIZE];
                    load_macro_message(9, playback);
                    if (playback[0] != '\0' && (uint8_t)playback[0] != 0xFF) {
                        cw_put_string(playback);
                    } else {
                        beep(400, 120);
                    }
                }
                continue;
            }

            // ===== F10: SAVE SPEED & PITCH TO EEPROM =====
            if (ps2_byte == 0x09 && !extended) {
                save_settings();
                beep(1400, 80);
                continue;
            }

            // ===== HARDCODED PRE-SET MACROS =====
            if (ps2_byte == 0x05 && !mem_busy) {
                cw_put_string("CQ CQ CQ DE VU3AVE VU3AVE VU3AVE PSE K ");
                beep(1000, 60);
                continue;
            }
            if (ps2_byte == 0x06 && !mem_busy) {
                cw_put_string("QRZ ? DE VU3AVE K ");
                beep(1000, 60);
                continue;
            }
            if (ps2_byte == 0x04 && !mem_busy) {
                cw_put_string("UR RST 599 599 ");
                beep(1000, 60);
                continue;
            }

            // STATE ADJUSTMENTS
            if (ps2_byte == 0x66) { // Backspace
                cw_backspace();
                beep(1000, 30);
                continue;
            }
            if (ps2_byte == 0x78) { // F11: Pause/Resume
                cw_paused ^= 1;
                beep(cw_paused ? 400 : 500, 60);
                continue;
            }
            if (ps2_byte == 0x07) { // F12: Urgent Clear Stop
                cw_stop_all();
                beep(200, 80);
                continue;
            }

            // ===== EXTENDED INTERFACE KEYS =====
            if (extended) {
                extended = 0;
                if (ps2_byte == 0x7D) { // Page Up
                    if (WPM < 40) WPM++;
                    update_wpm();
                    beep(1000, 40);
                    continue;
                }
                if (ps2_byte == 0x7A) { // Page Down
                    if (WPM > 5) WPM--;
                    update_wpm();
                    beep(1000, 40);
                    continue;
                }
                if (ps2_byte == 0x74) { // Right Arrow
                    if (sidetone_freq < 1400) sidetone_freq += 5;
                    OCR2 = (F_CPU / (2UL * 8 * sidetone_freq)) - 1;
                    beep(sidetone_freq, 40);
                    continue;
                }
                if (ps2_byte == 0x6B) { // Left Arrow
                    if (sidetone_freq > 200) sidetone_freq -= 5;
                    OCR2 = (F_CPU / (2UL * 8 * sidetone_freq)) - 1;
                    beep(sidetone_freq, 40);
                    continue;
                }
            }

            // ===== ESC AUDIO MUTE CONTROL =====
            if (ps2_byte == 0x76) {
                sidetone_enabled ^= 1;
                if (sidetone_enabled) {
                    beep(1000, 60);
                } else {
                    OCR2 = (F_CPU / (2UL * 8 * 400)) - 1;
                    TCCR2 |= (1 << COM20);
                    _delay_ms(30);
                    TCCR2 &= ~(1 << COM20);
                    OCR2 = (F_CPU / (2UL * 8 * sidetone_freq)) - 1;
                }
                continue;
            }

            // ===== STANDARD CHARACTER PROCESSING =====
            char c = ps2_to_ascii(ps2_byte);
            if (c) {
                if (recording_mode && record_length < 30) {
                    record_buffer[record_length++] = c;
                    record_buffer[record_length] = '\0';
                }
                cw_put(c);
            }
        }
    }
}
