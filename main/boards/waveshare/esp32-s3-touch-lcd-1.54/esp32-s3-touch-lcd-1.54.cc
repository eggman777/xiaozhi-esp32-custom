#include "wifi_board.h"
#include "codecs/box_audio_codec.h"
#include "display/lcd_display.h"
#include "display/eye_face.h"
#include "display/lvgl_display/lvgl_theme.h"
#include "system_reset.h"
#include "application.h"
#include "button.h"
#include "config.h"
#include "mcp_server.h"

#include <esp_log.h>
#include "i2c_device.h"
#include <driver/i2c_master.h>
#include <wifi_station.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>

#include <esp_timer.h>

#include "power_save_timer.h"
#include "assets/lang_config.h"

#include <esp_lcd_touch_cst816s.h>
#include <esp_lvgl_port.h>
#include "driver/gpio.h"

#include "iot_button.h"

#undef M_PI
#include "qmi8658.h"
#include "home_ui.h"

#include <cmath>
#include <cstdio>

#include "power_manager.h"
#include "esp_ota_ops.h"

#define TAG "waveshare_esp32_s3_touch_lcd_1_54"

class CustomButton: public Button{
public:
    void OnPressDownDel(void) {
        if (button_handle_ == nullptr) {
            return;
        }
        on_press_down_ = NULL;
        iot_button_unregister_cb(button_handle_, BUTTON_PRESS_DOWN, nullptr);
    }
    void OnPressUpDel(void) {
        if (button_handle_ == nullptr) {
            return;
        }
        on_press_up_ = NULL;
        iot_button_unregister_cb(button_handle_, BUTTON_PRESS_UP, nullptr);
    }
};



class HomeDisplay : public SpiLcdDisplay {
public:
    using SpiLcdDisplay::SpiLcdDisplay;

    ~HomeDisplay() override {
        delete eye_face_;
        eye_face_ = nullptr;
    }

    // Swap the static emoji for the procedural eyes. Everything else in the chat
    // UI keeps its original layout: the eyes live inside emoji_box_, so the
    // existing show/hide paths (preview image, backlight sleep) still apply.
    void SetupUI() override {
        if (eyes_created_) {
            return;
        }
        SpiLcdDisplay::SetupUI();
        if (!IsSetupUICalled()) {
            return;
        }
        eyes_created_ = true;

        DisplayLockGuard lock(this);
        lv_obj_set_size(emoji_box_, LV_HOR_RES, LV_VER_RES);
        lv_obj_align(emoji_box_, LV_ALIGN_CENTER, 0, 0);
        lv_obj_remove_flag(emoji_box_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(emoji_box_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(emoji_label_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(emoji_image_, LV_OBJ_FLAG_HIDDEN);

        eye_face_ = new EyeFace();
        if (auto* theme = static_cast<LvglTheme*>(current_theme_)) {
            eye_face_->SetColors(theme->text_color(), theme->background_color());
        }
        // bold layout, tuned offline on the 240x240 panel: 55x108 eye, 41px apart.
        EyeFace::Layout layout;
        layout.scale = 0.72f;
        layout.half = 48.0f;
        layout.center_y = 104;
        eye_face_->Create(emoji_box_, layout);
    }

    // Voice conversation runs on the desk stage (B layout): the dialogue text
    // and emotions are mirrored into the stage bubble / eyes instead of the
    // full-screen eyes page. The classic chat UI still receives them so the
    // page stays consistent if it is ever shown again.
    void SetChatMessage(const char* role, const char* content) override {
        SpiLcdDisplay::SetChatMessage(role, content);
        HomeUI::GetInstance().OnAiChatMessage(role, content);
    }

    bool SetEmotion(const char* emotion) override {
        HomeUI::GetInstance().OnAiEmotion(emotion);
        if (eye_face_ == nullptr) {
            return SpiLcdDisplay::SetEmotion(emotion);
        }
        DisplayLockGuard lock(this);
        return eye_face_->SetEmotion(emotion);
    }

    // Transient touch / idle-director reaction. Does not override a conversation
    // emotion, and eases back to idle after duration_ms on its own.
    void ReactEmotion(const char* emotion, uint32_t duration_ms) override {
        if (eye_face_ == nullptr) {
            return;
        }
        DisplayLockGuard lock(this);
        eye_face_->React(emotion, duration_ms);
    }

    // Finger-drag look: no forced blink, otherwise every move re-arms the blink
    // and the eyes flutter. Atomic stores only, safe from the LVGL input hook.
    void LookAt(float dir, float strength) override {
        if (eye_face_ == nullptr) {
            return;
        }
        eye_face_->LookAt(dir, strength, false);
    }

    void SetTheme(Theme* theme) override {
        SpiLcdDisplay::SetTheme(theme);
        if (eye_face_ != nullptr) {
            DisplayLockGuard lock(this);
            if (auto* lvgl_theme = static_cast<LvglTheme*>(current_theme_)) {
                eye_face_->SetColors(lvgl_theme->text_color(), lvgl_theme->background_color());
            }
        }
    }

    // Powered by the QMI8658 once the IMU task feeds it; unused until then.
    void SetTilt(float x, float y) {
        if (eye_face_ != nullptr) {
            eye_face_->SetTilt(x, y);
        }
    }

    void SetupHomeUI() override {
        HomeUI::GetInstance().Init(this);
    }

private:
    EyeFace* eye_face_ = nullptr;
    bool eyes_created_ = false;
};

class CustomBoard : public WifiBoard {
private:
    CustomButton pwr_button_;
    CustomButton volume_up_button_;
    CustomButton volume_down_button_;
    i2c_master_bus_handle_t i2c_bus_;
    LcdDisplay* display_;
    PowerManager* power_manager_ = nullptr;
    PowerSaveTimer* power_save_timer_ = nullptr;
    qmi8658_dev_t imu_dev_{};
    bool imu_ready_ = false;

    void InitializePowerManager() {
        power_manager_ = new PowerManager(BATTERY_CHARGING_PIN, BATTERY_ADC_PIN, BATTERY_EN_PIN);
        power_manager_->PowerON();
    }

    void InitializePowerSaveTimer() {
        power_save_timer_ = new PowerSaveTimer(-1, 60, 300);
        power_save_timer_->OnEnterSleepMode([this]() {
            auto display = GetDisplay();
            display->SetChatMessage("system", "");
            display->SetEmotion("sleepy");
            GetBacklight()->SetBrightness(20);
        });
        power_save_timer_->OnExitSleepMode([this]() {
            auto display = GetDisplay();
            display->SetChatMessage("system", "");
            display->SetEmotion("neutral");
            GetBacklight()->RestoreBrightness();
        });
        power_save_timer_->OnShutdownRequest([this]() {
            power_manager_->PowerOff();
        });
        power_save_timer_->SetEnabled(true);
    }

    void InitializeI2c() {
        // Initialize I2C peripheral
        i2c_master_bus_config_t i2c_bus_cfg = {
            .i2c_port = (i2c_port_t)0,
            .sda_io_num = AUDIO_CODEC_I2C_SDA_PIN,
            .scl_io_num = AUDIO_CODEC_I2C_SCL_PIN,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .intr_priority = 0,
            .trans_queue_depth = 0,
            .flags = {
                .enable_internal_pullup = 1,
            },
        };
        ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_bus_cfg, &i2c_bus_));
    }

    void InitializeImu() {
        ESP_LOGI(TAG, "Initializing QMI8658 IMU...");
        esp_err_t imu_ret = qmi8658_init(&imu_dev_, i2c_bus_, QMI8658_ADDRESS_HIGH);
        ESP_LOGI(TAG, "qmi8658_init ret=%d", (int)imu_ret);
        if (imu_ret == ESP_OK) {
            qmi8658_set_accel_unit_mps2(&imu_dev_, true);
            qmi8658_set_gyro_unit_rads(&imu_dev_, true);
            imu_ready_ = true;
            ESP_LOGI(TAG, "QMI8658 IMU initialized");
        } else {
            ESP_LOGW(TAG, "QMI8658 IMU init failed");
        }
    }
    
    void InitializeSpi() {
        ESP_LOGI(TAG, "Initialize QSPI bus");
        spi_bus_config_t buscfg = {};
        buscfg.mosi_io_num = DISPLAY_MOSI_PIN;
        buscfg.miso_io_num = DISPLAY_MISO_PIN;
        buscfg.sclk_io_num = DISPLAY_CLK_PIN;
        buscfg.quadwp_io_num = GPIO_NUM_NC;
        buscfg.quadhd_io_num = GPIO_NUM_NC;
        buscfg.max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    void InitializeTouch()
    {
        esp_err_t ret = ESP_OK;
        esp_lcd_touch_handle_t touch_handle;

        esp_lcd_panel_io_handle_t tp_io_handle = NULL;

        esp_lcd_panel_io_i2c_config_t tp_io_config = {};
        tp_io_config.dev_addr = ESP_LCD_TOUCH_IO_I2C_CST816S_ADDRESS;
        tp_io_config.scl_speed_hz = 100000;
        tp_io_config.control_phase_bytes = 1;
        tp_io_config.dc_bit_offset = 0;
        tp_io_config.lcd_cmd_bits = 8;
        tp_io_config.lcd_param_bits = 0;
        tp_io_config.flags.disable_control_phase = 1;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(i2c_bus_, &tp_io_config, &tp_io_handle));

        esp_lcd_touch_config_t tp_cfg = {
            .x_max = DISPLAY_WIDTH,
            .y_max = DISPLAY_HEIGHT,
            .rst_gpio_num = TOOUCH_RST_PIN,
            .int_gpio_num = TOOUCH_INT_PIN,
            .flags = {
                .swap_xy = 0,
                .mirror_x = 0,
                .mirror_y = 0,
            },
        };
        ESP_LOGI(TAG, "Initialize touch controller CST816");
        ret = esp_lcd_touch_new_i2c_cst816s(tp_io_handle, &tp_cfg, &touch_handle);
        if (ret == ESP_OK)
        {
            const lvgl_port_touch_cfg_t touch_cfg = {
                .disp = lv_display_get_default(), 
                .handle = touch_handle,
            };
            lvgl_port_add_touch(&touch_cfg);
            ESP_LOGI(TAG, "Touch panel initialized successfully");
        }
    }

    void InitializeLcdDisplay() {
        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;
        // 液晶屏控制IO初始化
        ESP_LOGI(TAG, "Install panel IO");
        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = DISPLAY_CS_PIN;
        io_config.dc_gpio_num = DISPLAY_DC_PIN;
        io_config.spi_mode = DISPLAY_SPI_MODE;
        // 60 MHz halves the per-frame transfer time versus the stock 40 MHz and
        // stays inside the ST7789 write-cycle spec (16 ns -> 62.5 MHz).
        io_config.pclk_hz = 60 * 1000 * 1000;
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 8;
        io_config.lcd_param_bits = 8;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI3_HOST, &io_config, &panel_io));


        // 初始化液晶屏驱动芯片
        ESP_LOGI(TAG, "Install LCD driver");
        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = DISPLAY_RST_PIN;
        panel_config.rgb_ele_order = DISPLAY_RGB_ORDER;
        panel_config.bits_per_pixel = 16;

        ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(panel_io, &panel_config, &panel));
         
       
        esp_lcd_panel_reset(panel);
 
        esp_lcd_panel_init(panel);
        esp_lcd_panel_invert_color(panel, DISPLAY_INVERT_COLOR);
        esp_lcd_panel_swap_xy(panel, DISPLAY_SWAP_XY);
        esp_lcd_panel_mirror(panel, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);

        
        display_ = new HomeDisplay(panel_io, panel,
                                    DISPLAY_WIDTH, DISPLAY_HEIGHT, DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY
                                    );
    }

    void InitializeButtons() {

        pwr_button_.OnPressUp([this]() {
            pwr_button_.OnClick([this]() {
                auto& app = Application::GetInstance();
                app.ToggleChatState();
            });
            pwr_button_.OnLongPress([this]() {
                printf("Power button long press\n");
                // gpio_set_level(BATTERY_EN_PIN, 0);
                if (power_manager_ != nullptr){
                    power_manager_->PowerOff();
                }
            });

            pwr_button_.OnDoubleClick([this]() {
                static uint8_t brightness_last = 0;
                auto backlight = Board::GetInstance().GetBacklight();
                if (backlight->brightness() == 0) {
                    brightness_last = 0;
                    if (brightness_last == 0) {
                        backlight->SetBrightness(50, true);
                    } else {
                        backlight->SetBrightness(brightness_last, true);
                    }
                } else {
                    brightness_last = backlight->brightness();
                    backlight->SetBrightness(0);
                }
            });
            pwr_button_.OnMultipleClick([this]() {
                EnterWifiConfigMode();
            }, 3);
            pwr_button_.OnPressUpDel();
        });

        volume_up_button_.OnClick([this]() {
            auto codec = Board::GetInstance().GetAudioCodec();
            auto volume = codec->output_volume() + 10;
            if (volume > 100) {
                volume = 100;
            }
            codec->SetOutputVolume(volume);
            GetDisplay()->ShowNotification(Lang::Strings::VOLUME + std::to_string(volume/10));
        });

        volume_up_button_.OnLongPress([this]() {
            Board::GetInstance().GetAudioCodec()->SetOutputVolume(100);
            GetDisplay()->ShowNotification(Lang::Strings::MAX_VOLUME);
        });

        volume_down_button_.OnClick([this]() {
            auto codec = Board::GetInstance().GetAudioCodec();
            auto volume = codec->output_volume() - 10;
            if (volume < 0) {
                volume = 0;
            }
            codec->SetOutputVolume(volume);
            GetDisplay()->ShowNotification(Lang::Strings::VOLUME + std::to_string(volume/10));
        });

        volume_down_button_.OnLongPress([this]() {
            Board::GetInstance().GetAudioCodec()->SetOutputVolume(0);
            GetDisplay()->ShowNotification(Lang::Strings::MUTED);
        });

#if CONFIG_USE_DEVICE_AEC
        volume_down_button_.OnDoubleClick([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateIdle) {
                app.SetAecMode(app.GetAecMode() == kAecOff ? kAecOnDeviceSide : kAecOff);
            }
        });
#endif
    }

    // 初始化工具
    void InitializeTools() {
        auto &mcp_server = McpServer::GetInstance();
        mcp_server.AddTool("self.system.reconfigure_wifi",
            "Reboot the device and enter WiFi configuration mode.\n"
            "**CAUTION** You must ask the user to confirm this action.",
            PropertyList(), [this](const PropertyList& properties) {
                EnterWifiConfigMode();
                return true;
            });

        mcp_server.AddTool("self.imu.get_orientation",
            "读取设备当前姿态（IMU）。返回俯仰角 pitch、横滚角 roll（单位：度），以及三轴加速度(m/s^2)和三轴角速度(rad/s)。当用户询问设备是否倾斜、朝向、是否放平、晃动等状态时调用。",
            PropertyList(),
            [this](const PropertyList&) -> ReturnValue {
                if (!imu_ready_) {
                    return std::string("IMU not initialized");
                }
                qmi8658_data_t data;
                if (qmi8658_read_sensor_data(&imu_dev_, &data) != ESP_OK) {
                    return std::string("IMU read failed");
                }
                constexpr float kPi = 3.14159265358979323846f;
                float ax = data.accelX, ay = data.accelY, az = data.accelZ;
                float pitch = atan2f(-ax, sqrtf(ay * ay + az * az)) * 180.0f / kPi;
                float roll = atan2f(ay, az) * 180.0f / kPi;
                char buf[192];
                snprintf(buf, sizeof(buf),
                         "pitch=%.1f deg, roll=%.1f deg, accel=(%.2f, %.2f, %.2f) m/s^2, gyro=(%.2f, %.2f, %.2f) rad/s",
                         pitch, roll, ax, ay, az, data.gyroX, data.gyroY, data.gyroZ);
                return std::string(buf);
            });
    }

public:
    CustomBoard() :
        pwr_button_(PWR_BUTTON_GPIO),
        volume_up_button_(VOLUME_UP_BUTTON_GPIO),
        volume_down_button_(VOLUME_DOWN_BUTTON_GPIO) {
        InitializePowerManager();
        InitializePowerSaveTimer();
        InitializeI2c();
        InitializeImu();
        InitializeSpi();
        InitializeLcdDisplay();
        InitializeTouch();
        InitializeButtons();
        InitializeTools();
        GetBacklight()->RestoreBrightness();
    }

    virtual AudioCodec* GetAudioCodec() override {
       static BoxAudioCodec audio_codec(
            i2c_bus_, 
            AUDIO_INPUT_SAMPLE_RATE, 
            AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_GPIO_MCLK, 
            AUDIO_I2S_GPIO_BCLK, 
            AUDIO_I2S_GPIO_WS, 
            AUDIO_I2S_GPIO_DOUT, 
            AUDIO_I2S_GPIO_DIN,
            AUDIO_CODEC_PA_PIN, 
            AUDIO_CODEC_ES8311_ADDR, 
            AUDIO_CODEC_ES7210_ADDR, 
            true);
        return &audio_codec;
    }

    virtual Display* GetDisplay() override {
        return display_;
    }

    virtual bool ReadAccelerometer(float& x, float& y, float& z) override {
        if (!imu_ready_) {
            return false;
        }
        qmi8658_data_t data;
        if (qmi8658_read_sensor_data(&imu_dev_, &data) != ESP_OK) {
            return false;
        }
        x = data.accelX;
        y = data.accelY;
        z = data.accelZ;
        return true;
    }

    virtual Backlight* GetBacklight() override {
        static PwmBacklight backlight(DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT);
        return &backlight;
    }

    virtual bool GetBatteryLevel(int &level, bool& charging, bool& discharging) override {
        static bool last_discharging = false;
        charging = power_manager_->IsCharging();
        discharging = power_manager_->IsDischarging();
        if (discharging != last_discharging) {
            power_save_timer_->SetEnabled(discharging);
            last_discharging = discharging;
        }

        level = power_manager_->GetBatteryLevel();
        return true;
    }

    virtual void SetPowerSaveLevel(PowerSaveLevel level) override {
        if (level != PowerSaveLevel::LOW_POWER) {
            power_save_timer_->WakeUp();
        }
        WifiBoard::SetPowerSaveLevel(level);
    }
};

DECLARE_BOARD(CustomBoard);
