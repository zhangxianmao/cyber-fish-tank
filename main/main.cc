#include "app/tank_app.h"
#include "bsp/board.h"

#include <esp_err.h>
#include <esp_log.h>
#include <nvs_flash.h>

extern "C" void app_main(void) {
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    ESP_LOGI("main", "=== Cyber Fish Tank (quandong-s3-dev) ===");
    ESP_ERROR_CHECK(bsp::Board::GetInstance().Init());

    static app::TankApp tank_app;
    if (!tank_app.Init()) {
        ESP_LOGE("main", "TankApp init failed!");
        return;
    }

    tank_app.RunLoop();
}
