/* Includes ------------------------------------------------------------------ */

#include "thermo.h"

#include <math.h>
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* Defines ------------------------------------------------------------------- */

/* GPIO52 是 ADC2 通道 3。 */
#define THERMO_ADC_UNIT     ADC_UNIT_2
#define THERMO_ADC_CHANNEL  ADC_CHANNEL_3
#define THERMO_SAMPLES      8
#define THERMO_PERIOD_MS    200

/* 10K NTC，3.3 V 系统里实测分压电源 3.278 V，经 10 kΩ 上拉，热敏电阻到地。
 * ADC 满量程是片内基准，未校准按标称 3.3 V。分压电源实测 3.278 V，两者不同，不能约掉。 */
#define THERMO_ADC_FS_V     3.3f
#define THERMO_VCC_V        3.278f
#define THERMO_ADC_MAX      4095.0f
#define THERMO_RUP_KOHM     10.0f
#define THERMO_R25_KOHM     10.0f
#define THERMO_B            3435.0f
#define THERMO_T25_K        298.15f
#define THERMO_TEMP_MIN_C   (-40.0f)
#define THERMO_TEMP_MAX_C   150.0f
/* THERMO_TEMP_INVALID 在 thermo.h 里，是 thermo_get() 对外契约的一部分。 */

/* Variables ----------------------------------------------------------------- */

static const char *TAG = "thermo";

static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali;
static TaskHandle_t s_task;
static volatile bool s_run;
static volatile bool s_ready;
static volatile int s_raw;
static volatile int s_mv;
/* 初始就是哨兵：任意时刻调 thermo_get() 都安全，未采样过读出的就是 THERMO_TEMP_INVALID。 */
static volatile int s_temp_c_x100 = THERMO_TEMP_INVALID;

/* Private ------------------------------------------------------------------- */

/* 有校准数据时用 eFuse 的曲线拟合，raw 换成真实毫伏。没有就退回标称 3.3 V 满量程。 */
static bool cali_init(void)
{
    const adc_cali_curve_fitting_config_t cfg = {
        .unit_id = THERMO_ADC_UNIT,
        .chan = THERMO_ADC_CHANNEL,
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_12,
    };
    esp_err_t err = adc_cali_create_scheme_curve_fitting(&cfg, &s_cali);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "adc cali ok");
        return true;
    }
    s_cali = NULL;
    ESP_LOGW(TAG, "adc cali not available %s, use nominal 3.3 V", esp_err_to_name(err));
    return false;
}

static int raw_to_mv(int raw)
{
    int mv = 0;

    if (s_cali && adc_cali_raw_to_voltage(s_cali, raw, &mv) == ESP_OK) {
        return mv;
    }
    return (int)((float)raw * THERMO_ADC_FS_V * 1000.0f / THERMO_ADC_MAX);
}

/* 原始值换热敏阻值，单位 kΩ。分压电源 3.278 V，脚电压用校准后的毫伏。 */
static float raw_to_kohm(int raw, int mv)
{
    float v;
    float top;

    if (raw <= 0 || raw >= (int)THERMO_ADC_MAX) {
        return -1.0f;
    }
    v = (float)mv / 1000.0f;
    top = THERMO_VCC_V - v;
    if (top <= 0.001f) {
        return -1.0f;
    }
    return THERMO_RUP_KOHM * v / top;
}

/* B25/85=3435：T = B·T25 / (T25·ln(R/R25) + B)。25–85 ℃ 较准，两端会漂。 */
static int kohm_to_c_x100(float r_kohm)
{
    float t_k = (THERMO_B * THERMO_T25_K) /
                (THERMO_T25_K * logf(r_kohm / THERMO_R25_KOHM) + THERMO_B);
    float t_c = t_k - 273.15f;

    return (int)lrintf(t_c * 100.0f);
}

/* 原始值换成 0.01 摄氏度。碰到 0 或满刻度视为探头异常。 */
static int raw_to_c_x100(int raw, int mv)
{
    float r_kohm = raw_to_kohm(raw, mv);
    int t;

    if (r_kohm <= 0.0f) {
        return THERMO_TEMP_INVALID;
    }
    t = kohm_to_c_x100(r_kohm);
    if (t < (int)(THERMO_TEMP_MIN_C * 100.0f) || t > (int)(THERMO_TEMP_MAX_C * 100.0f)) {
        return THERMO_TEMP_INVALID;
    }
    return t;
}

static void thermo_task(void *arg)
{
    int sum = 0;
    int got = 0;

    (void)arg;
    while (s_run) {
        for (int i = 0; i < THERMO_SAMPLES; i++) {
            int raw = 0;
            if (adc_oneshot_read(s_adc, THERMO_ADC_CHANNEL, &raw) == ESP_OK) {
                sum += raw;
                got++;
            }
        }
        if (got > 0) {
            s_raw = sum / got;
            s_mv = raw_to_mv(s_raw);
            s_temp_c_x100 = raw_to_c_x100(s_raw, s_mv);
            s_ready = true;
        } else {
            s_ready = false;
        }
        sum = 0;
        got = 0;
        vTaskDelay(pdMS_TO_TICKS(THERMO_PERIOD_MS));
    }
    s_task = NULL;
    vTaskDelete(NULL);
}

/* Public -------------------------------------------------------------------- */

esp_err_t thermo_init(void)
{
    const adc_oneshot_unit_init_cfg_t unit = {
        .unit_id = THERMO_ADC_UNIT,
    };
    const adc_oneshot_chan_cfg_t chan = {
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_12,
    };

    if (s_adc) {
        return ESP_OK;
    }
    ESP_RETURN_ON_ERROR(adc_oneshot_new_unit(&unit, &s_adc), TAG, "adc unit");
    ESP_RETURN_ON_ERROR(adc_oneshot_config_channel(s_adc, THERMO_ADC_CHANNEL, &chan), TAG, "adc chan");
    (void)cali_init();

    s_run = true;
    if (xTaskCreate(thermo_task, "thermo", 2048, NULL, 3, &s_task) != pdPASS) {
        s_run = false;
        ESP_LOGE(TAG, "task failed");
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "gpio52 adc2 ch3, %d ms, beta 3435", THERMO_PERIOD_MS);
    return ESP_OK;
}

void thermo_get(int *raw, int *millivolt, int *temp_c_x100)
{
    if (raw) {
        *raw = s_raw;
    }
    if (millivolt) {
        *millivolt = s_mv;
    }
    if (temp_c_x100) {
        *temp_c_x100 = s_temp_c_x100;
    }
}

bool thermo_ready(void)
{
    return s_ready;
}
