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
#include "myspi.h"

//Change these references if you want to utilize another resolution for an lcd
//I am using a 135 * 240 res lcd
#define LCD_HOST SPI2_HOST
#define H_RES 135
#define V_RES 240
#define ROWS 10 //rows per draw call; V_RES must divide evenly

#define BAR_W 8 //8 x 240 x 2 = 3840 B per column, the size in the results table
#define MODE 3 // 0 = esp_lcd, 1=myspi polled 64 8, 2= myspi DMA, 3 = DMA + double buffer
#define USE_MY_SPI (MODE != 0)
#define BAR_PITCH 10
#define NCH 13




//includes for benchmark
#include "esp_timer.h"
#include "esp_log.h"

#define BENCH 1 // 1 = run the benchmark, 0 = normal bar graph
#define BENCH_RUNS 20


//Static for mode 3
static uint16_t *colbuf[2]; //Mode 3 alternates these
static esp_lcd_panel_io_handle_t io; // local in dispaly_test the bench needs it
static uint16_t *fillbuf; // esp_lcd fill strip


static uint16_t dev_count[14] = { 0, 3, 1, 4, 2, 5, 7, 2, 1, 3, 4, 6, 2, 1 }; //defined in scan.c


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

static void send_px(const void *p, size_t n)
{
#if MODE == 1
    for(size_t o = 0; o < n; o+=64)
        myspi_data((const uint8_t *)p + o, n-o < 64 ? n-o : 64);
#else
    myspi_pixels(p, n);
#endif
}

static void draw_bar(int i, int h, uint16_t bar_color, uint16_t bg)
{
#if MODE == 3
    static int k;
    col = colbuf[k ^= 1]; //fill this one while the other is still going out by DMA
#endif    
    for (int y = 0; y < V_RES; y++)
        for (int x = 0; x < BAR_W; x++)
            col[y * BAR_W + x] = (y >= V_RES - h) ? bar_color : bg;   // bar grows up from the bottom
    int x0 = 2 + i * BAR_PITCH;
#if !USE_MY_SPI
    esp_lcd_panel_draw_bitmap(panel, x0, 0, x0 + BAR_W, V_RES, col);
    xSemaphoreTake(done, portMAX_DELAY);          // wait before reusing col
#else
    //Benchmark
    int xs = 52 + x0, xe = xs+BAR_W-1, ys = 40, ye = 40 + V_RES-1; //same gap as set_gap(52,40)
    myspi_cmd(0x2A); myspi_data((uint8_t[]){ xs >> 8, xs, xe>>8, xe}, 4);
    myspi_cmd(0x2B); myspi_data((uint8_t[]){ ys >> 8, ys, ye>>8, ye}, 4);
    myspi_cmd(0x2C);
    send_px(col, BAR_W * V_RES * 2); //3840 B, under the 4092 single-descriptor limit
#if MODE != 3
    myspi_wait(); //single buffer: must finish before col is refilled
#endif
#endif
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

static void my_fill(uint16_t c)
{
     //for DMA
    static uint8_t strip[H_RES * ROWS * 2] __attribute__((aligned(4)));

    for(int i = 0; i < H_RES * ROWS; i++) { strip[2*i] = c >> 8; strip[2*i+1] = c & 0xFF; }
    for(int y = 0; y < V_RES; y += ROWS) {
        int x0 = 52, x1 = 52 + H_RES, y0 = 40+y, y1 = y0 + ROWS;
        myspi_cmd(0x2A); myspi_data((uint8_t[]) { x0 >> 8, x0, (x1-1)>>8, x1-1}, 4); //column address, pulled from page 195 from the ST7889 driver informaition
        myspi_cmd(0x2B); myspi_data((uint8_t[]) {y0>>8, y0, (y1-1)>>8, y1-1}, 4);//row addr, raset pulled from page 197 from the ST7889 driver information
        //memory write, pulled from page 199 of the ST driver info. Call the command then feed in N parameters
        
        //Old version without DMA (Will add a if statement later)
        //  myspi_cmd(0x2C);
        //for(size_t o = 0; o < sizeof strip; o+= 64)
        //     myspi_data(strip + o, (sizeof strip - o) < 64 ? (sizeof strip - o) : 64);

        //New version
        myspi_cmd(0x2C);
        send_px(strip, sizeof strip); //polled 64 B chunks in MODE 1, DMA otherwise
        

    }
    myspi_wait();

}

static void t_fill(void)
{
#if USE_MY_SPI
    my_fill(0x0000);
#else
    fill(panel, fillbuf, 0x0000);
    esp_lcd_panel_io_tx_param(io, 0x00, NULL, 0); //NOP: returns once queued transfers are done
    xSemaphoreTake(done, 0); //drain, or the next draw_bar wont really wait
#endif
}
// myspi_wait() returns at once when nothing is in flight, so it's harmless in MODE 0
static void t_col(void)   { draw_bar(0, 100, 0x07E0, 0x0000); myspi_wait(); }
static void t_frame(void) { for (int c = 0; c < NCH; c++) draw_bar(c, 100, 0x07E0, 0x0000); myspi_wait(); }

#if BENCH
static volatile uint32_t spins;
static void spin_task(void *arg) { for (;;) spins++; }   // only runs while the bench task is blocked

static int64_t bench(const char *name, void (*f)(void))
{
    int64_t sum = 0, lo = INT64_MAX, hi = 0;
    for (int r = 0; r < BENCH_RUNS; r++) {
        int64_t t0 = esp_timer_get_time();
        f();
        int64_t d = esp_timer_get_time() - t0;
        sum += d; if (d < lo) lo = d; if (d > hi) hi = d;
    }
    ESP_LOGI("BENCH", "mode %d %-6s avg %lld us, min %lld, max %lld", MODE, name, sum / BENCH_RUNS, lo, hi);
    return sum / BENCH_RUNS;
}

static uint32_t spins_per_sec(bool drawing)
{
    uint32_t s0 = spins;
    int64_t t0 = esp_timer_get_time();
    if (drawing) while (esp_timer_get_time() - t0 < 1000000) t_frame();
    else vTaskDelay(pdMS_TO_TICKS(1000));
    return (uint64_t)(spins - s0) * 1000000 / (esp_timer_get_time() - t0);
}

static void bench_task(void *arg)
{
    bench("fill", t_fill);
    bench("column", t_col);
    int64_t f = bench("frame", t_frame);
    ESP_LOGI("BENCH", "mode %d fps %.1f", MODE, 1e6 / f);

    TaskHandle_t spin;
    xTaskCreatePinnedToCore(spin_task, "spin", 2048, NULL, 1, &spin, 1);   // same core, lower priority
    uint32_t idle = spins_per_sec(false), busy = spins_per_sec(true);
    vTaskDelete(spin);
    ESP_LOGI("BENCH", "mode %d cpu free: %lu/s idle, %lu/s drawing (%lu%%)",
             MODE, idle, busy, busy / (idle / 100));
    vTaskDelete(NULL);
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
        .max_transfer_sz = BAR_W * V_RES * 2, //a whole column in one transaction (>= the 2700 B fill strip)
    };
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO));

    done = xSemaphoreCreateBinary(); // must exist before color data is set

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
    //perform the hardware reset in either case
    gpio_set_level(23,0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(23,1);
    vTaskDelay(pdMS_TO_TICKS(10));
    myspi_cmd(0x11); //sleep out
    vTaskDelay(pdMS_TO_TICKS(100));//wait 100 ms
   
    //MADCTL
    myspi_cmd(0x36); //memory access contorol
    myspi_data((uint8_t[]){0x00}, 1);

    //COLMOD
    myspi_cmd(0x3A); //pixel format 16-bit
    myspi_data((uint8_t[]){0x55},1);

    //RAMCTRL
    myspi_cmd(0xB0);
    myspi_data((uint8_t[]){0x00, 0xF0}, 2); //RAM control
   
    
    myspi_cmd(0x21); //inversion on
    myspi_cmd(0x29); //display on
    gpio_set_level(4, 1); //backlight on
#endif //closes the init #if !USE_MY_SPI / #else

    //shared by every MODE from here on
#if !USE_MY_SPI
    fillbuf = heap_caps_malloc(H_RES * ROWS * 2, MALLOC_CAP_DMA);
    assert(fillbuf);
#endif
    colbuf[0] = heap_caps_malloc(BAR_W * V_RES * 2, MALLOC_CAP_DMA);
    colbuf[1] = heap_caps_malloc(BAR_W * V_RES * 2, MALLOC_CAP_DMA);
    assert(colbuf[0] && colbuf[1]);
    col = colbuf[0];
    t_fill();   // clear to black once
#if BENCH
    xTaskCreatePinnedToCore(bench_task, "bench", 4096, NULL, 5, NULL, 1);
#else
    xTaskCreatePinnedToCore(bars_task, "bars", 4096, NULL, 4, NULL, 1);
#endif
}

void app_main(void) { display_test(); }