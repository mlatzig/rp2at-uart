/* rtc_i2c.c - see rtc_i2c.h. */
#include "rp2atu/port/rtc_i2c.h"

#include <stdbool.h>
#include <string.h>

#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/i2c.h"
#include "hardware/timer.h"

#define HALF_CLOCK_US 5u /* bus recovery: 100 kHz */

static bool ready;
static uint32_t peri_hz; /* clk_peri at the last baud rate set-up */
static rtc_i2c_stats_t st;

/* open drain by hand: low = output 0, high = input (the pull-ups) */
static void line(unsigned pin, bool high)
{
    gpio_set_dir(pin, high ? GPIO_IN : GPIO_OUT);
    busy_wait_us_32(HALF_CLOCK_US);
}

/* the pads' pull-ups on (parallel to R4/R5) */
static void pins_pull_up(void)
{
    gpio_pull_up(RU_RTC_SDA_PIN);
    gpio_pull_up(RU_RTC_SCL_PIN);
}

/* The DS3231 is not reset with the RP2040: after a reset in the middle of a read it may still drive SDA low. Up to 9
 * SCL clocks until it lets SDA go, then a STOP (data sheet: "I2C interface reset"). */
static void bus_recover(void)
{
    gpio_init(RU_RTC_SDA_PIN); /* SIO, input, output value 0 */
    gpio_init(RU_RTC_SCL_PIN);
    pins_pull_up();
    busy_wait_us_32(HALF_CLOCK_US);
    if (gpio_get(RU_RTC_SDA_PIN))
        return;
    st.recoveries++;
    for (unsigned i = 0; i < 9u && !gpio_get(RU_RTC_SDA_PIN); i++) {
        line(RU_RTC_SCL_PIN, false);
        line(RU_RTC_SCL_PIN, true);
    }
    /* STOP: SDA low -> high while SCL is high */
    line(RU_RTC_SCL_PIN, false);
    line(RU_RTC_SDA_PIN, false);
    line(RU_RTC_SCL_PIN, true);
    line(RU_RTC_SDA_PIN, true);
}

/* recovery, then I2C1 from reset (i2c_init resets the block) and the pins to I2C */
static void bus_setup(void)
{
    bus_recover();
    peri_hz = clock_get_hz(clk_peri);
    st.baud_hz = i2c_init(i2c1, RTC_I2C_HZ);
    gpio_set_function(RU_RTC_SDA_PIN, GPIO_FUNC_I2C);
    gpio_set_function(RU_RTC_SCL_PIN, GPIO_FUNC_I2C);
    pins_pull_up();
}

void rtc_i2c_init(void)
{
    if (!ready) {
        bus_setup();
        ready = true;
    } else if (clock_get_hz(clk_peri) != peri_hz) { /* the divider follows clk_peri (bench `c 200|252`) */
        peri_hz = clock_get_hz(clk_peri);
        st.baud_hz = i2c_set_baudrate(i2c1, RTC_I2C_HZ);
    }
}

static uint32_t limit_us(unsigned n) { return RTC_I2C_TIMEOUT_US + RTC_I2C_BYTE_US * n; }

/* A failed transfer: counted; after a timeout the SDK leaves the block in the middle of the transfer - set it up again
 * (with a bus recovery). */
static bool failed(int rc)
{
    if (rc == PICO_ERROR_TIMEOUT) {
        st.timeouts++;
        bus_setup();
    } else if (rc == PICO_ERROR_GENERIC) {
        st.nacks++;
    } else {
        st.other++;
    }
    return false;
}

static uint32_t begin(void)
{
    rtc_i2c_init();
    st.transfers++;
    return time_us_32();
}

static bool end(uint32_t t0, bool ok)
{
    const uint32_t us = time_us_32() - t0;
    st.last_us = us;
    if (us > st.max_us)
        st.max_us = us;
    return ok;
}

/* register address with a repeated start, then n bytes */
static bool bus_read(void *ctx, uint8_t reg, uint8_t *buf, unsigned n)
{
    (void)ctx;
    const uint32_t t0 = begin();
    if (n == 0u)
        return end(t0, failed(PICO_ERROR_INVALID_ARG));
    int rc = i2c_write_timeout_us(i2c1, DS3231_ADDR, &reg, 1u, true, limit_us(1u));
    if (rc != 1)
        return end(t0, failed(rc));
    rc = i2c_read_timeout_us(i2c1, DS3231_ADDR, buf, n, false, limit_us(n));
    if (rc != (int)n)
        return end(t0, failed(rc));
    return end(t0, true);
}

/* register address and the n bytes in one transfer */
static bool bus_write(void *ctx, uint8_t reg, const uint8_t *buf, unsigned n)
{
    (void)ctx;
    uint8_t out[1u + DS3231_REGS];
    const uint32_t t0 = begin();
    if (n == 0u || n > DS3231_REGS)
        return end(t0, failed(PICO_ERROR_INVALID_ARG));
    out[0] = reg;
    memcpy(&out[1], buf, n);
    int rc = i2c_write_timeout_us(i2c1, DS3231_ADDR, out, n + 1u, false, limit_us(n + 1u));
    if (rc != (int)(n + 1u))
        return end(t0, failed(rc));
    return end(t0, true);
}

static const ds3231_bus_t bus = {bus_read, bus_write, NULL};

const ds3231_bus_t *rtc_i2c_bus(void)
{
    return &bus;
}

uint32_t rtc_i2c_errors(void)
{
    return st.nacks + st.timeouts + st.other;
}

const rtc_i2c_stats_t *rtc_i2c_stats(void)
{
    return &st;
}
