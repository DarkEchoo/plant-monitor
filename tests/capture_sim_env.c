#define _POSIX_C_SOURCE 200809L

#include "sensors/capture.h"
#include "sensors/capture_linux.h"
#include "sensors/i2c_linux.h"

#include <errno.h>
#include <string.h>

/*
 * test-capture-sim: the real plant-capture main (src/capture_main.c),
 * built for the supervisor process tests with the I2C device replaced.
 * - capture_main.c is compiled with
 *   -Dcapture_linux_env=test_capture_linux_env, so its env comes from
 *   below: the real clocks, sleep, clock trust and stop handlers, but
 *   is_simulated = 1 (every line is labelled SIMULATED) and an
 *   open_device that "opens" a fake device whose every transfer fails
 *   with EREMOTEIO, as if the sensor were unplugged. Capture then stays
 *   DEGRADED and retries, which is what the tests need.
 * - src/sensors/i2c_linux.c is NOT linked. i2c_linux_open is defined
 *   here and only fails, so no path to /dev/i2c-N exists in this
 *   program even if the env replacement were missed.
 */

void test_capture_linux_env(capture_env *env);

/* fail_xfer: every transfer fails, like a sensor that does not answer. */
static i2c_result fail_xfer(size_t len)
{
    i2c_result r;

    r.status = I2C_STATUS_OS_ERROR;
    r.os_errno = EREMOTEIO;
    r.requested_len = len;
    r.transferred_len = 0;
    return r;
}

/* fake_write, fake_read: the device's transfers; both always fail. */
static i2c_result fake_write(void *ctx, const uint8_t *buf, size_t len)
{
    (void)ctx;
    (void)buf;
    return fail_xfer(len);
}

static i2c_result fake_read(void *ctx, uint8_t *buf, size_t len)
{
    (void)ctx;
    (void)buf;
    return fail_xfer(len);
}

/* fake_ok: a wait or close that succeeds at once. */
static i2c_result fake_ok(void)
{
    i2c_result r;

    memset(&r, 0, sizeof r);
    r.status = I2C_STATUS_OK;
    return r;
}

static i2c_result fake_wait(void *ctx, uint32_t duration_us)
{
    (void)ctx;
    (void)duration_us;
    return fake_ok();
}

static i2c_result fake_close(void *ctx)
{
    (void)ctx;
    return fake_ok();
}

static const i2c_device_ops fake_ops = {fake_write, fake_read, fake_wait,
                                        fake_close};

/* fake_open: a fake, SIMULATED device; never touches /dev. */
static i2c_result fake_open(void *ctx, i2c_device *dev, unsigned bus_number,
                            uint8_t address_7bit, int *cleanup_errno)
{
    (void)ctx;
    (void)bus_number;
    dev->ops = &fake_ops;
    dev->ctx = NULL;
    dev->address_7bit = address_7bit;
    dev->is_simulated = 1;
    *cleanup_errno = 0;
    return fake_ok();
}

/* i2c_linux_open: the guard. Replaces the real one; only fails. */
i2c_result i2c_linux_open(i2c_device *dev, unsigned bus_number,
                          uint8_t address_7bit, int *cleanup_errno)
{
    i2c_result r;

    (void)dev;
    (void)bus_number;
    (void)address_7bit;
    *cleanup_errno = 0;
    r.status = I2C_STATUS_OS_ERROR;
    r.os_errno = ENODEV;
    r.requested_len = 0;
    r.transferred_len = 0;
    return r;
}

/* test_capture_linux_env: the real env, SIMULATED, with fake_open. */
void test_capture_linux_env(capture_env *env)
{
    capture_linux_env(env);
    env->open_device = fake_open;
    env->is_simulated = 1;
}
