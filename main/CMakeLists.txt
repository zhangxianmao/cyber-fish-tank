idf_component_register(
    SRCS
        "main.cc"
        "bsp/board.cc"
        "assets/asset_store.cc"
        "gfx/band_worker.cc"
        "gfx/canvas.cc"
        "sim/realistic_tank.cc"
        "koi/koi_assets.cc"
        "koi/koi_spine.cc"
        "koi/koi_renderer.cc"
        "koi/koi_pond_scene.cc"
        "app/tank_app.cc"
    INCLUDE_DIRS
        "."
        "bsp"
        "assets"
        "gfx"
        "sim"
        "koi"
        "app"
    EMBED_FILES "fish_turn_atlas.bin" "fish_pectoral_rigs.bin"
    PRIV_REQUIRES
        driver
        esp_driver_gpio
        esp_driver_i2c
        esp_driver_ledc
        esp_driver_spi
        esp_lcd
        esp_timer
        nvs_flash
        spiffs
)

spiffs_create_partition_image(assets ../spiffs_assets FLASH_IN_PROJECT)
