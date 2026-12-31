// SPDX-License-Identifier: Apache-2.0
// An output that is high for some time after the last trigger and low otherwise.
#pragma once
#include <mutex>

#include "driver/gpio.h"
#include "esp_timer.h"

class OutputPin {
    const int m_pin; // -1: none
    std::mutex m_lock;
    esp_timer_handle_t m_timer = nullptr;
    int64_t m_until = 0;

    static void on_timer(void *arg)
    {
        auto *o = static_cast<OutputPin *>(arg);
        std::lock_guard<std::mutex> lock(o->m_lock);
        // A trigger may have extended the time while this waited for the lock.
        if (esp_timer_get_time() >= o->m_until - 1000) gpio_set_level((gpio_num_t)o->m_pin, 0);
    }

public:
    explicit OutputPin(int pin) : m_pin(pin) {}
    int pin() const { return m_pin; }

    esp_err_t init()
    {
        if (m_pin < 0) return ESP_OK;
        const esp_timer_create_args_t t = {.callback = on_timer, .arg = this, .name = "output"};
        gpio_config_t io = {};
        io.pin_bit_mask = 1ULL << m_pin;
        io.mode = GPIO_MODE_INPUT_OUTPUT; // the input shows the level that is really on the pin
        gpio_set_level((gpio_num_t)m_pin, 0);
        const esp_err_t err = gpio_config(&io);
        return err == ESP_OK ? esp_timer_create(&t, &m_timer) : err;
    }

    void high_for(uint32_t ms)
    {
        if (!m_timer) return;
        std::lock_guard<std::mutex> lock(m_lock);
        const int64_t now = esp_timer_get_time();
        m_until = now + ms * 1000LL;
        gpio_set_level((gpio_num_t)m_pin, 1);
        esp_timer_stop(m_timer);
        esp_timer_start_once(m_timer, m_until - now);
    }

    void low()
    {
        if (!m_timer) return;
        std::lock_guard<std::mutex> lock(m_lock);
        m_until = 0;
        esp_timer_stop(m_timer);
        gpio_set_level((gpio_num_t)m_pin, 0);
    }

    bool level() const { return m_pin >= 0 && gpio_get_level((gpio_num_t)m_pin); }
};
