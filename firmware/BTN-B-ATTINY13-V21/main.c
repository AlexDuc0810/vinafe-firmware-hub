/*
 * VINA FE - ATtiny13A Mode B (2-Stage Fixed-Pause Timer) Firmware
 * Hardware: HP250418 01569 GBF ver 2_1 (ATtiny13A SOIC-8)
 *
 * Pinout:
 *   Pin 1 (PB5 / RESET) : ISP RESET (R1 pull-up, C4 cap)
 *   Pin 2 (PB3)         : Relay Output (via R2 -> Q1 NPN -> RL1 + LED D3), Active HIGH
 *   Pin 3 (PB4 / ADC2)  : 20K Potentiometer Wiper (0..5V)
 *   Pin 4 (GND)         : Ground
 *   Pin 5 (PB0 / MOSI)  : Jumper NPN/PNP via R6 (HIGH = NPN, LOW = PNP)
 *   Pin 6 (PB1 / MISO)  : Sensor IN via R4 + Zener D1 + R5(10K) to PB2
 *   Pin 7 (PB2 / SCK)   : Pull-up/Pull-down assist via R5(10K), Header PB2 to GND
 *   Pin 8 (VCC)         : +5V (from U2 7805)
 *
 * Clock: Internal 9.6 MHz / 8 = 1.2 MHz (Factory Default Fuses: LFUSE=0x6A, HFUSE=0xFF)
 *
 * Sequence (Cach B - Fixed-Pause 2-Stage Cycle):
 *   1. Sensor IN active >= detect_ds -> Read pot T (t_min_ds..t_max_ds), Relay ON for T
 *   2. After T                       -> Relay OFF for fixed pause_sec seconds (independent of IN)
 *   3. After pause_sec               -> Relay ON for mult * T (default 3 * T)
 *   4. After mult * T                -> Relay OFF
 *   5. If wait_rel == 1              -> Wait for IN inactive >= 0.5s before allowing next cycle
 */

#define F_CPU 1200000UL

#include <avr/io.h>
#include <avr/interrupt.h>
#include <avr/pgmspace.h>
#include <avr/wdt.h>
#include <stdint.h>

#define PIN_MODE_SEL   PB0
#define PIN_SENSOR_IN  PB1
#define PIN_PULL_CTRL  PB2
#define PIN_RELAY      PB3
#define PIN_POT        PB4

#define RELAY_ON()     (PORTB |=  (1 << PIN_RELAY))
#define RELAY_OFF()    (PORTB &= ~(1 << PIN_RELAY))

typedef struct {
    uint8_t magic[4];    /* 0xA5, 0x5A, 0xF1, 0x13 */
    uint8_t mode;        /* 2 = Cach B */
    uint8_t t_min_ds;    /* Offset 5: T min in 0.1s (default 10 = 1.0s) */
    uint8_t t_max_ds;    /* Offset 6: T max in 0.1s (default 50 = 5.0s) */
    uint8_t mult;        /* Offset 7: 2nd flush multiplier (default 3 => 3*T) */
    uint8_t detect_ds;   /* Offset 8: Trigger filter in 0.1s (default 5 = 0.5s) */
    uint8_t pause_sec;   /* Offset 9: Fixed pause between flush 1 & 2 in seconds (default 5s) */
    uint8_t wait_rel;    /* Offset 10: 1 = wait for IN release before retrigger, 0 = allow immediate repeat */
    uint8_t reserved;    /* Offset 11: 0 */
} config_b_t;

const config_b_t g_cfg PROGMEM __attribute__((used)) = {
    { 0xA5, 0x5A, 0xF1, 0x13 },
    2,
    10,  /* 1.0 s */
    50,  /* 5.0 s */
    3,   /* x3 */
    5,   /* 0.5 s */
    5,   /* 5 s pause */
    1,   /* wait release = ON */
    0
};

static uint8_t cfg_read(uint8_t offset) {
    const uint8_t *base = (const uint8_t *)&g_cfg;
    __asm__ volatile ("" : "+r" (base));
    return pgm_read_byte(base + offset);
}

#define CFG_OFF_T_MIN_DS   5
#define CFG_OFF_T_MAX_DS   6
#define CFG_OFF_MULT       7
#define CFG_OFF_DETECT_DS  8
#define CFG_OFF_PAUSE_SEC  9
#define CFG_OFF_WAIT_REL   10

static volatile uint8_t g_ms_sub = 0;
static volatile uint8_t g_tick_10ms = 0;

ISR(TIM0_COMPA_vect) {
    uint8_t s = g_ms_sub + 1;
    if (s >= 10) {
        s = 0;
        g_tick_10ms++;
    }
    g_ms_sub = s;
}

static void timer0_init(void) {
    TCCR0A = (1 << WGM01);
    TCCR0B = (1 << CS01);
    OCR0A  = 149;
    TIMSK0 = (1 << OCIE0A);
}

static void adc_init(void) {
    ADMUX  = (1 << ADLAR) | (1 << MUX1);
    ADCSRA = (1 << ADEN) | (1 << ADPS2);
    DIDR0  = (1 << ADC2D);
}

static uint8_t adc_read_avg(void) {
    uint16_t sum = 0;
    for (uint8_t i = 0; i < 4; i++) {
        ADCSRA |= (1 << ADSC);
        while (ADCSRA & (1 << ADSC)) { }
        sum += ADCH;
    }
    return (uint8_t)(sum >> 2);
}

static uint16_t read_pot_ticks(void) {
    uint8_t t_min = cfg_read(CFG_OFF_T_MIN_DS);
    uint8_t t_max = cfg_read(CFG_OFF_T_MAX_DS);
    if (t_max < t_min) t_max = t_min;
    uint8_t adc = adc_read_avg();
    uint8_t span = t_max - t_min;
    uint8_t t_ds = t_min + (uint8_t)(((uint16_t)adc * span + 127) >> 8);
    if (t_ds == 0) t_ds = 1;
    return (uint16_t)t_ds * 10;
}

static uint8_t wait_tick_10ms(void) {
    while (g_tick_10ms == 0) {
        wdt_reset();
    }
    cli();
    uint8_t dt = g_tick_10ms;
    g_tick_10ms = 0;
    sei();
    return dt;
}

static void delay_10ms_units(uint8_t ticks) {
    while (ticks > 0) {
        uint8_t dt = wait_tick_10ms();
        ticks = (dt >= ticks) ? 0 : (uint8_t)(ticks - dt);
    }
}

static uint8_t is_sensor_active(uint8_t is_npn) {
    uint8_t pin_high = (PINB & (1 << PIN_SENSOR_IN)) ? 1 : 0;
    return is_npn ? (!pin_high) : pin_high;
}

enum {
    ST_IDLE = 0,
    ST_FLUSH1,
    ST_PAUSE,
    ST_FLUSH2,
    ST_WAIT_RELEASE
};

int main(void) {
    RELAY_OFF();
    DDRB = (1 << PIN_RELAY);
    PORTB = 0x00;

    timer0_init();
    adc_init();
    wdt_enable(WDTO_1S);
    sei();

    delay_10ms_units(20);

    uint8_t is_npn = (PINB & (1 << PIN_MODE_SEL)) ? 1 : 0;

    if (is_npn) {
        PORTB |= (1 << PIN_SENSOR_IN) | (1 << PIN_PULL_CTRL);
        delay_10ms_units(1);
        if (PINB & (1 << PIN_PULL_CTRL)) {
            DDRB  |= (1 << PIN_PULL_CTRL);
            PORTB |= (1 << PIN_PULL_CTRL);
        }
    } else {
        PORTB &= ~((1 << PIN_SENSOR_IN) | (1 << PIN_PULL_CTRL));
        DDRB  |=  (1 << PIN_PULL_CTRL);
    }

    delay_10ms_units(5);
    (void)adc_read_avg();

    uint8_t  state = ST_IDLE;
    uint16_t timer_ticks = 0;
    uint16_t saved_t1_ticks = 0;
    uint16_t filter_ticks = 0;

    uint16_t detect_req = (uint16_t)cfg_read(CFG_OFF_DETECT_DS) * 10;
    uint16_t pause_req  = (uint16_t)cfg_read(CFG_OFF_PAUSE_SEC) * 100;
    uint8_t  mult       = cfg_read(CFG_OFF_MULT);
    uint8_t  wait_rel   = cfg_read(CFG_OFF_WAIT_REL);
    if (mult == 0) mult = 1;

    while (1) {
        uint8_t dt = wait_tick_10ms();
        uint8_t active = is_sensor_active(is_npn);

        switch (state) {
            case ST_IDLE:
                RELAY_OFF();
                if (active) {
                    filter_ticks += dt;
                    if (filter_ticks >= detect_req) {
                        filter_ticks = 0;
                        saved_t1_ticks = read_pot_ticks();
                        timer_ticks = saved_t1_ticks;
                        RELAY_ON();
                        state = ST_FLUSH1;
                    }
                } else {
                    filter_ticks = 0;
                }
                break;

            case ST_FLUSH1:
                RELAY_ON();
                if (timer_ticks > dt) {
                    timer_ticks -= dt;
                } else {
                    RELAY_OFF();
                    timer_ticks = pause_req;
                    state = (pause_req > 0) ? ST_PAUSE : ST_FLUSH2;
                    if (state == ST_FLUSH2) {
                        timer_ticks = saved_t1_ticks * mult;
                        RELAY_ON();
                    }
                }
                break;

            case ST_PAUSE:
                RELAY_OFF();
                if (timer_ticks > dt) {
                    timer_ticks -= dt;
                } else {
                    timer_ticks = saved_t1_ticks * mult;
                    RELAY_ON();
                    state = ST_FLUSH2;
                }
                break;

            case ST_FLUSH2:
                RELAY_ON();
                if (timer_ticks > dt) {
                    timer_ticks -= dt;
                } else {
                    RELAY_OFF();
                    filter_ticks = 0;
                    state = wait_rel ? ST_WAIT_RELEASE : ST_IDLE;
                }
                break;

            case ST_WAIT_RELEASE:
                RELAY_OFF();
                if (!active) {
                    filter_ticks += dt;
                    if (filter_ticks >= 50) { /* 0.5s released */
                        filter_ticks = 0;
                        state = ST_IDLE;
                    }
                } else {
                    filter_ticks = 0;
                }
                break;

            default:
                RELAY_OFF();
                state = ST_IDLE;
                break;
        }
    }

    return 0;
}
