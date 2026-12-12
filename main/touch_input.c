#include "touch_input.h"
#include "board_io.h"
#include "board_pins.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_check.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

static TaskHandle_t task;
static QueueHandle_t events;
static portMUX_TYPE lock=portMUX_INITIALIZER_UNLOCKED;
static touch_input_stats_t stats;
static const char *TAG="touch";

static void touch_irq(void *arg)
{
    BaseType_t wake=pdFALSE;
    vTaskNotifyGiveFromISR(task,&wake);
    if(wake) portYIELD_FROM_ISR();
}
touch_input_stats_t touch_input_stats(void)
{
    portENTER_CRITICAL(&lock);
    touch_input_stats_t copy=stats;
    portEXIT_CRITICAL(&lock);
    return copy;
}
bool touch_input_pop(touch_input_event_t *out)
{
    return events && xQueueReceive(events,out,0)==pdTRUE;
}
static void touch_task(void *arg)
{
    touch_track_t track={0};
    touch_raw_observer_t observer={0};
    uint32_t sequence=0;
    int64_t last_start=0;
    for(;;) {
        // IRQ accelerates reads; a 5ms fallback also observes release if no IRQ arrives.
        // This is a host polling period, NOT the panel report rate or guaranteed latency.
        uint32_t pending=ulTaskNotifyTake(pdTRUE,pdMS_TO_TICKS(5));
        int64_t start=esp_timer_get_time();
        uint8_t raw[TOUCH_SAMPLE_BYTES];
        esp_err_t err=board_touch_read_raw(raw);
        int64_t done=esp_timer_get_time();
        if (err == ESP_OK) touch_observe_raw(&observer,raw,track.blocked);
        else observer.single_before = false;
        touch_event_t ev=err==ESP_OK?touch_decode(&track,raw+1):touch_cancel(&track);
        bool overflow=false;
        if(ev.kind!=TOUCH_NONE) {
            touch_input_event_t msg={.event=ev,.read_done_us=done,.sequence=++sequence};
            if(xQueueSend(events,&msg,0)!=pdTRUE) {
                // Never silently drop a release and leave a future gesture consumer pressed.
                // This task is the sole producer; flush stale events, then deliver cancellation.
                touch_input_event_t discarded;
                while(xQueueReceive(events,&discarded,0)==pdTRUE) {}
                touch_cancel(&track);
                msg.event=(touch_event_t){.kind=TOUCH_CANCEL,.x=track.x,.y=track.y};
                xQueueSend(events,&msg,0);overflow=true;
            }
        }
        portENTER_CRITICAL(&lock);
        ++stats.reads;stats.errors+=err!=ESP_OK;
        stats.raw=observer.stats;
        stats.irqs+=pending;stats.coalesced_irqs+=pending>1?pending-1:0;
        stats.queue_overflows+=overflow;
        stats.downs+=ev.kind==TOUCH_DOWN;stats.ups+=ev.kind==TOUCH_UP;
        stats.pairs+=ev.kind==TOUCH_PAIR_BEGIN || ev.kind==TOUCH_PAIR_RESUME;
        stats.cancels+=ev.kind==TOUCH_CANCEL || overflow;
        stats.down=track.down;stats.x=track.x;stats.y=track.y;
        uint32_t duration=(uint32_t)(done-start);
        uint32_t gap=last_start?(uint32_t)(start-last_start):0;
        if(duration>stats.max_read_us) stats.max_read_us=duration;
        if(gap>stats.max_poll_gap_us) stats.max_poll_gap_us=gap;
        portEXIT_CRITICAL(&lock);
        last_start=start;
        // Prevent a noisy interrupt pin from creating an unbounded busy loop.
        vTaskDelay(1);
    }
}
esp_err_t touch_input_start(void)
{
    if(task) return ESP_ERR_INVALID_STATE;
    const gpio_config_t cfg={.pin_bit_mask=1ULL<<PIN_TP_INT_N,.mode=GPIO_MODE_INPUT,
        .pull_up_en=GPIO_PULLUP_DISABLE,.pull_down_en=GPIO_PULLDOWN_DISABLE,
        .intr_type=GPIO_INTR_NEGEDGE}; // Existing external 10k pull-up.
    ESP_RETURN_ON_ERROR(gpio_config(&cfg),TAG,"IRQ pin");
    esp_err_t err=gpio_install_isr_service(0);
    if(err!=ESP_OK && err!=ESP_ERR_INVALID_STATE) return err;
    events=xQueueCreate(64,sizeof(touch_input_event_t));
    if(!events) return ESP_ERR_NO_MEM;
    // Keep acquisition off the main drawing loop; LCD ISR can still preempt it.
    if(xTaskCreatePinnedToCore(touch_task,"touch_input",4096,NULL,9,&task,1)!=pdPASS) {
        vQueueDelete(events);events=NULL;return ESP_ERR_NO_MEM;
    }
    err=gpio_isr_handler_add(PIN_TP_INT_N,touch_irq,NULL);
    if(err!=ESP_OK) {
        vTaskDelete(task);task=NULL;vQueueDelete(events);events=NULL;
    }
    return err;
}
