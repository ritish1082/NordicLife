/*
 * Multi-Sensor Application for nRF7002-DK
 * Reads: MPU6050 IMU, BMP280 Barometer, HW-103 Soil Moisture Sensor
 */

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/sys/printk.h>

/* Sensor aliases from devicetree */
#define IMU_NODE  DT_ALIAS(imu0)
#define BARO_NODE DT_ALIAS(baro0)
#define LED_NODE  DT_ALIAS(alertled)

/* GPIO spec for LED */
static const struct gpio_dt_spec led = GPIO_DT_SPEC_GET(LED_NODE, gpios);

/* ADC channel from devicetree */
static const struct adc_dt_spec adc_chan = ADC_DT_SPEC_GET_BY_IDX(DT_PATH(zephyr_user), 0);

/* CALIBRATION VALUES FOR HW-103 SOIL MOISTURE SENSOR
 * Measured values from actual sensor:
 * - In air (dry): ~1900 mV
 * - In water (wet): ~1300 mV
 */
#define DRY_MV   1900   /* Voltage in dry air (millivolts) */
#define WET_MV   1300   /* Voltage in water (millivolts) */

/* Alert threshold */
#define MOISTURE_ALERT_THRESHOLD 85  /* Turn on LED above 85% */

/* Moving average filter for stable readings */
#define FILTER_DEPTH 4
static uint16_t adc_buffer[FILTER_DEPTH];
static uint8_t buf_index = 0;

static int clamp(int v, int min, int max)
{
    if (v < min) return min;
    if (v > max) return max;
    return v;
}

static int soil_moisture_percent(int mv)
{
    int percent = (DRY_MV - mv) * 100 / (DRY_MV - WET_MV);
    return clamp(percent, 0, 100);
}

int main(void)
{
    const struct device *mpu = DEVICE_DT_GET(IMU_NODE);
    const struct device *bmp = DEVICE_DT_GET_OR_NULL(BARO_NODE);

    bool bmp_ok = false;
    bool adc_ok = false;
    int ret, err;

    uint16_t adc_sample;
    struct adc_sequence sequence = {
        .buffer = &adc_sample,
        .buffer_size = sizeof(adc_sample),
    };

    printk("\n=== Multi-Sensor Application Starting ===\n");
    printk("Sensors: MPU6050 + BMP280 + HW-103 Soil Moisture\n");
    printk("Alert: LED activates when moisture > %d%%\n\n", MOISTURE_ALERT_THRESHOLD);

    /* Initialize LED */
    if (!gpio_is_ready_dt(&led)) {
        printk("[ERROR] LED GPIO not ready\n");
        return 0;
    }
    ret = gpio_pin_configure_dt(&led, GPIO_OUTPUT_INACTIVE);
    if (ret < 0) {
        printk("[ERROR] LED GPIO configure failed: %d\n", ret);
        return 0;
    }
    printk("[OK] Alert LED configured (P0.28)\n");

    /* Initialize MPU6050 (required) */
    if (!device_is_ready(mpu)) {
        printk("ERROR: MPU6050 not ready!\n");
        return 0;
    }
    printk("[OK] MPU6050 IMU ready\n");

    /* Initialize BMP280 (optional) */
    if (bmp && device_is_ready(bmp)) {
        bmp_ok = true;
        printk("[OK] BMP280 Barometer ready\n");
    } else {
        printk("[SKIP] BMP280 not available\n");
    }

    /* Initialize ADC for HW-103 soil moisture sensor */
    if (adc_is_ready_dt(&adc_chan)) {
        err = adc_channel_setup_dt(&adc_chan);
        if (err == 0) {
            adc_ok = true;
            printk("[OK] ADC ready (HW-103 Soil Moisture on P0.04)\n");
        } else {
            printk("[ERROR] ADC channel setup failed: %d\n", err);
        }
    } else {
        printk("[ERROR] ADC device not ready\n");
    }

    printk("\nStarting sensor readings...\n");
    printk("========================================\n");

    /* Main sensor reading loop */
    while (1) {
        /* === MPU6050 IMU === */
        struct sensor_value ax, ay, az;
        struct sensor_value gx, gy, gz;
        struct sensor_value t_mpu;

        ret = sensor_sample_fetch(mpu);
        if (ret < 0) {
            printk("MPU6050 fetch failed: %d\n", ret);
            k_sleep(K_SECONDS(1));
            continue;
        }

        sensor_channel_get(mpu, SENSOR_CHAN_ACCEL_X, &ax);
        sensor_channel_get(mpu, SENSOR_CHAN_ACCEL_Y, &ay);
        sensor_channel_get(mpu, SENSOR_CHAN_ACCEL_Z, &az);
        sensor_channel_get(mpu, SENSOR_CHAN_GYRO_X, &gx);
        sensor_channel_get(mpu, SENSOR_CHAN_GYRO_Y, &gy);
        sensor_channel_get(mpu, SENSOR_CHAN_GYRO_Z, &gz);
        sensor_channel_get(mpu, SENSOR_CHAN_DIE_TEMP, &t_mpu);

        printk("\n[MPU6050 IMU]\n");
        printk("  Accel (m/s²): X=%.2f Y=%.2f Z=%.2f\n",
               sensor_value_to_double(&ax),
               sensor_value_to_double(&ay),
               sensor_value_to_double(&az));
        printk("  Gyro (rad/s): X=%.2f Y=%.2f Z=%.2f\n",
               sensor_value_to_double(&gx),
               sensor_value_to_double(&gy),
               sensor_value_to_double(&gz));
        printk("  Temp: %.1f°C\n", sensor_value_to_double(&t_mpu));

        /* === BMP280 Barometer === */
        if (bmp_ok) {
            struct sensor_value t_bmp, press;

            ret = sensor_sample_fetch(bmp);
            if (ret == 0) {
                sensor_channel_get(bmp, SENSOR_CHAN_AMBIENT_TEMP, &t_bmp);
                sensor_channel_get(bmp, SENSOR_CHAN_PRESS, &press);

                printk("\n[BMP280 Barometer]\n");
                printk("  Temperature: %.1f°C\n", sensor_value_to_double(&t_bmp));
                printk("  Pressure: %.2f kPa\n", sensor_value_to_double(&press));
            } else {
                printk("\n[BMP280] Read error: %d\n", ret);
            }
        }

        /* === HW-103 Soil Moisture === */
        if (adc_ok) {
            err = adc_sequence_init_dt(&adc_chan, &sequence);
            if (err == 0) {
                err = adc_read(adc_chan.dev, &sequence);
                if (err == 0) {
                    int32_t mv_value = adc_sample;
                    err = adc_raw_to_millivolts_dt(&adc_chan, &mv_value);
                    
                    if (err == 0) {
                        /* Apply moving average filter */
                        adc_buffer[buf_index++] = mv_value;
                        if (buf_index >= FILTER_DEPTH) {
                            buf_index = 0;
                        }

                        int sum = 0;
                        for (int i = 0; i < FILTER_DEPTH; i++) {
                            sum += adc_buffer[i];
                        }
                        int avg_mv = sum / FILTER_DEPTH;

                        /* Calculate moisture percentage */
                        int moisture_pct = soil_moisture_percent(avg_mv);

                        /* Control LED based on moisture level */
                        if (moisture_pct > MOISTURE_ALERT_THRESHOLD) {
                            gpio_pin_set_dt(&led, 1);
                            printk("\n[HW-103 Soil Moisture] ⚠️ ALERT: HIGH MOISTURE!\n");
                        } else {
                            gpio_pin_set_dt(&led, 0);
                            printk("\n[HW-103 Soil Moisture]\n");
                        }

                        printk("  ADC Raw: %d\n", adc_sample);
                        printk("  Voltage: %d mV (avg: %d mV)\n", mv_value, avg_mv);
                        printk("  Moisture: %d%%\n", moisture_pct);
                    } else {
                        printk("\n[HW-103] Voltage conversion failed: %d\n", err);
                    }
                } else {
                    printk("\n[HW-103] ADC read failed: %d\n", err);
                }
            }
        }

        printk("========================================\n");
        k_sleep(K_SECONDS(1));
    }

    return 0;
}