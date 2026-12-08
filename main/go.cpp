#include "go.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_system.h"
#include "esp_timer.h"

extern "C" {
#include "emuapi.h"
}
#include "c64_fabgl_bridge.h"

#ifdef HAS_SND
#include "AudioPlaySystem.h"
AudioPlaySystem audio;
#endif

#include "c64.h"

/* Core 0 task: PS/2 keyboard + Joystick Port 2 + F12 OSD + SID DAC DMA feed */
static void io_audio_task(void * args)
{
    (void)args;
    while (true) {
        c64_bridge_poll_input();
        uint16_t bClick = emu_DebounceLocalKeys();
        if (!c64_bridge_menu_is_open()) {
            emu_Input(bClick);
        }
#ifdef HAS_SND
        audio.step();
#else
        vTaskDelay(pdMS_TO_TICKS(10));
#endif
    }
}

void setup(void)
{
    emu_init();
    c64_Init();

#ifdef HAS_SND
    audio.begin();
    audio.start();
#endif

    /* Boot directly into C64 BASIC V2; press F12 anytime to open .prg/.d64 selector */
    xTaskCreatePinnedToCore(io_audio_task, "c64_io_audio", 6144, nullptr, 3, nullptr, 0);
}

void loop(void)
{
    c64_bridge_service_state_ops();
    if (c64_bridge_menu_is_open()) {
        vTaskDelay(pdMS_TO_TICKS(15));
        return;
    }
    emu_Step();
}
