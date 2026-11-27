#include <assert.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_st7789.h"

#define LCD_HOST SPI2_HOST
#define H_RES 135
#define V_RES 240
#define ROWS 10 //rows per draw call; V_RES must divide evenly

#define BAR_W 6
#define BAR_PITCH 10
#define NCH 13

//includes for benchmark
#include "esp_timer.h"
#include "esp_log.h"

#define BENCH 1 // 1 = run the benchmark, 0 = normal bar graph
#define BENCH_RUNS 20

#define USE_MY_SPI 0 //0= runs default, 1 runs custom driver



extern uint16_t dev_count[14]; //defined in scan.c


static SemaphoreHandle_t done; //given when a color transfer finishes
static esp_lcd_panel_handle_t panel; //file level, so bar task can use it
static uint16_t *col; //one bar column, DMA-capable mem

//runs in interrupt context when a color transfer finsihes
static bool on_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *e, void *ctx)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(done, &woken);
    return woken == pdTRUE;
}

static void draw_bar(int i, int h, uint16_t bar_color, uint16_t bg)
{
    for (int y = 0; y < V_RES; y++)
        for (int x = 0; x < BAR_W; x++)
            col[y * BAR_W + x] = (y >= V_RES - h) ? bar_color : bg;   // bar grows up from the bottom
    int x0 = 2 + i * BAR_PITCH;
    esp_lcd_panel_draw_bitmap(panel, x0, 0, x0 + BAR_W, V_RES, col);
    xSemaphoreTake(done, portMAX_DELAY);          // wait before reusing col
}

static void bars_task(void *arg)
{
    for (;;) {
        int max = 5;
        for (int c = 1; c <= NCH; c++) if (dev_count[c] > max) max = dev_count[c];
        for (int c = 1; c <= NCH; c++) {
            bool clear_ch = (c == 1 || c == 6 || c == 11);   // the non-overlapping channels
            draw_bar(c - 1, dev_count[c] * V_RES / max,
                     __builtin_bswap16(clear_ch ? 0x07E0 : 0x07FF), 0x0000);
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

//DEMO stuff changes

static void fill(esp_lcd_panel_handle_t p, uint16_t *buf, uint16_t color)
{
    for(int i = 0; i < H_RES * ROWS; i++) buf[i] = color;
    for(int y = 0; y < V_RES; y+=ROWS)
        esp_lcd_panel_draw_bitmap(p, 0, y, H_RES, y+ROWS, buf); //end is exclusive
}


#if BENCH
//Benchmark for displaying
static void bench_baseline(esp_lcd_panel_io_handle_t io, uint16_t *fillbuf)
{
    int64_t frame_sum = 0, fill_sum = 0;
    for(int r = 0; i < BENCH_RUNS; r++){
        int64_t t0 = esp_timer_get_time();
        for(int c = 1; c <= NCH; c++) draw_bar(c-1, 100, 0x07E0, 0x0000);
        frame_sum += esp_timer_get_time() - t0; //one 13-bar frame


        t0 = esp_timer_get_time();
        fill(panel,fillbuf, 0x0000);
        esp_lcd_panel_io_tx_param(io, 0x00, NULL, 0); //NOP returns once all quued transfers are done
        fill_sum ++ esp_timer_get_time() - t0; //one full-screen fill
    }
    ESP_LOGI("Bench", "avg of %d: frame=%lld us fill=%lld us",
        BENCH_RUNS, frame_sum / BENCH_RUNS, fill_sum / BENCH_RUNS);
}
#endif


void display_test(void)
{
#if !USE_MY_SPI
    gpio_config_t bk = {.mode = GPIO_MODE_OUTPUT, .pin_bit_mask = 1ULL << 4 };
    ESP_ERROR_CHECK(gpio_config(&bk));

    spi_bus_config_t bus = {
        .sclk_io_num = 18, .mosi_io_num = 19, .miso_io_num = -1,
        .quadwp_io_num = -1, .quadhd_io_num = -1,
        .max_transfer_sz = H_RES * ROWS * 2,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO));

    done = xSemaphoreCreateBinary(); // must exist before color data is set

    esp_lcd_panel_io_handle_t io;
    esp_lcd_panel_io_spi_config_t io_cfg = {
        .dc_gpio_num = 16, .cs_gpio_num = 5, .pclk_hz = 20 * 1000 * 1000,
        .lcd_cmd_bits = 8, .lcd_param_bits = 8, .spi_mode = 0, .trans_queue_depth = 10,
        .on_color_trans_done = on_done, .user_ctx = NULL,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(LCD_HOST, &io_cfg, &io));

    esp_lcd_panel_dev_config_t dev = {
        .reset_gpio_num = 23, .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB, .bits_per_pixel = 16,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(io, &dev, &panel));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel, true));   // try without if colors look right
    ESP_ERROR_CHECK(esp_lcd_panel_set_gap(panel, 52, 40));      // 135x240 offset, adjust if shifted
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel, true));
    gpio_set_level(4, 1);                                       // backlight; try 0 if dark
#else
    myspi_init();
#endif


    //new display
    // clear to black once, so the gaps between bars aren't random power-up data
    uint16_t *buf = heap_caps_malloc(H_RES * ROWS * 2, MALLOC_CAP_DMA);
    assert(buf);
    fill(panel, buf, 0x0000);
    vTaskDelay(pdMS_TO_TICKS(100));       // let the queued transfers finish
    xSemaphoreTake(done, 0);              // drain: the clear also triggered the callback
    
    col = heap_caps_malloc(BAR_W * V_RES * 2, MALLOC_CAP_DMA);
    assert(col);

#if BENCH
    bench_baseline(io, buf); //need buf so free afterward
    free(buf);
#else
    free(buf);
    xTaskCreatePinnedToCore(bars_task, "bars", 4096, NULL, 4, NULL, 1);   // core 1; Wi-Fi uses core 0
#endif
}