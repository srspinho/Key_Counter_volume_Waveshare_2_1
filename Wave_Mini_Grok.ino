/*********************************************************************
 * PROJETO: HID Remapper & System Monitor v2.1 - FINAL CORRIGIDO
 * Lua piscando + Alerta Teams desaparece automaticamente
 * AJAZZ AK820 + RP2350
 *********************************************************************/

#include "usbh_helper.h"
#include <U8g2lib.h>
#include <Wire.h>

/* --- CONFIGURAÇÕES --- */
U8G2_SSD1306_128X64_NONAME_F_HW_I2C u8g2(U8G2_R0, /* reset=*/ U8X8_PIN_NONE);

// Variáveis Globais
volatile uint32_t g_key_count = 0;
volatile uint8_t  g_volume = 50;
volatile bool     g_display_dirty = true;

unsigned long last_volume_time = 0;
unsigned long last_activity_time = 0;
unsigned long teams_alert_timeout = 0;

bool is_dimmed = false;
const uint32_t DIM_TIMEOUT = 30000;

// Teclado
volatile uint8_t dev_addr_keyboard = 0;
volatile uint8_t instance_keyboard = 0;
volatile uint64_t keys_currently_pressed = 0;

// FIFO
#define FIFO_DISPLAY_UPDATE  1

// Descritor HID
uint8_t const desc_hid_report[] = {
  TUD_HID_REPORT_DESC_KEYBOARD(HID_REPORT_ID(1)),
  TUD_HID_REPORT_DESC_CONSUMER(HID_REPORT_ID(2))
};

Adafruit_USBD_HID usb_hid(desc_hid_report, sizeof(desc_hid_report), HID_ITF_PROTOCOL_KEYBOARD, 2, false);

/* ================================================================
   CORE 1: SOMENTE USB HOST
   ================================================================ */
void setup1() {
  rp2040_configure_pio_usb();
  Wire.setSDA(4);
  Wire.setSCL(5);
  
  u8g2.begin();
  u8g2.setBusClock(800000UL);
  u8g2.setContrast(255);

  USBHost.begin(1);
}

void loop1() {
  USBHost.task();
}

/* ================================================================
   CORE 0: Processamento + Display
   ================================================================ */
void setup() {
  usb_hid.setReportCallback(NULL, set_report_callback);
  usb_hid.begin();
  pinMode(LED_BUILTIN, OUTPUT);
}

void loop() {
  uint32_t now = millis();

  // === Smart Dimming ===
  static uint32_t last_check = 0;
  if (g_key_count != last_check) {
    last_check = g_key_count;
    last_activity_time = now;
    if (is_dimmed) {
      u8g2.setContrast(255);
      is_dimmed = false;
      g_display_dirty = true;
    }
  }

  if (!is_dimmed && (now - last_activity_time > DIM_TIMEOUT)) {
    u8g2.setContrast(20);
    is_dimmed = true;
    g_display_dirty = true;
  }

  // === Forçar redraw periódico (essencial para pisca-pisca e timeout) ===
  static uint32_t last_forced_draw = 0;
  bool needs_forced_draw = is_dimmed || (now < teams_alert_timeout);

  if (needs_forced_draw && (now - last_forced_draw > 100)) {  // 10 FPS quando necessário
    g_display_dirty = true;
    last_forced_draw = now;
  }

  // === FIFO do Core 1 ===
  while (rp2040.fifo.available()) {
    if (rp2040.fifo.pop() == FIFO_DISPLAY_UPDATE) {
      g_display_dirty = true;
    }
  }

  if (g_display_dirty) {
    update_display();
    g_display_dirty = false;
  }
}

/* ================================================================
   DISPLAY
   ================================================================ */
void update_display() {
  u8g2.clearBuffer();

  u8g2.drawRFrame(0, 0, 128, 64, 4);

  u8g2.setFont(u8g2_font_6x12_tr);
  u8g2.drawStr(11, 12, "SYSTEM MONITOR v2.1");
  u8g2.drawHLine(4, 17, 120);

  uint32_t now = millis();

  // Alerta Teams (some sozinho após 1,5s)
  if (now < teams_alert_timeout) {
    u8g2.drawRFrame(18, 24, 92, 20, 3);
    u8g2.setFont(u8g2_font_6x10_tr);
    u8g2.drawStr(29, 37, "TEAMS MUTE");
  } 
  else {
    u8g2.setFont(u8g2_font_VCR_OSD_mn);
    char buf[12];
    sprintf(buf, "%lu", g_key_count);
    uint8_t x = (128 - u8g2.getStrWidth(buf)) / 2;
    u8g2.drawStr(x, 48, buf);
  }

  // Barra de Volume
  u8g2.drawRFrame(8, 53, 112, 8, 2);
  int barWidth = map(g_volume, 0, 100, 0, 106);
  if (barWidth > 0) {
    u8g2.drawRBox(11, 55, barWidth, 4, 1);
  }

  // === LUA PISCANDO (agora funciona) ===
  if (is_dimmed) {
    if ((now % 2000) < 1100) {
      u8g2.drawCircle(115, 27, 5);
      u8g2.setDrawColor(0);
      u8g2.drawCircle(111, 24, 5, U8G2_DRAW_ALL);
      u8g2.setDrawColor(1);
    }
  }

  u8g2.sendBuffer();
}

/* ================================================================
   TECLADO (sem alterações)
   ================================================================ */
void process_kbd_report(hid_keyboard_report_t const *report) {
  uint64_t new_pressed = 0;
  bool any_new_key = false;
  unsigned long now = millis();

  for (uint8_t i = 0; i < 6; i++) {
    uint8_t key = report->keycode[i];
    if (key != 0) new_pressed |= (1ULL << key);
  }

  uint64_t newly_pressed = new_pressed & ~keys_currently_pressed;

  while (newly_pressed) {
    uint8_t key = __builtin_ctzll(newly_pressed);
    static unsigned long last_key_time[256] = {0};

    if (now - last_key_time[key] >= 30) {
      g_key_count++;
      last_key_time[key] = now;
      any_new_key = true;
    }
    newly_pressed &= ~(1ULL << key);
  }

  keys_currently_pressed = new_pressed;

  if (any_new_key) {
    rp2040.fifo.push_nb(FIFO_DISPLAY_UPDATE);
  }
}

void remap_key(hid_keyboard_report_t const *original, hid_keyboard_report_t *remapped) {
  memcpy(remapped, original, sizeof(hid_keyboard_report_t));
  bool altGr = (original->modifier & KEYBOARD_MODIFIER_RIGHTALT);

  for (uint8_t i = 0; i < 6; i++) {
    uint8_t key = original->keycode[i];
    if (key == 0) continue;

    if (altGr && key == HID_KEY_R) {
      remapped->modifier &= ~KEYBOARD_MODIFIER_RIGHTALT;
      remapped->keycode[i] = 0x64;
    }
    else if (altGr && key == HID_KEY_M) {
      remapped->modifier &= ~KEYBOARD_MODIFIER_RIGHTALT;
      remapped->modifier |= (KEYBOARD_MODIFIER_LEFTCTRL | KEYBOARD_MODIFIER_LEFTSHIFT);
      teams_alert_timeout = millis() + 1500;   // 1,5 segundos
      rp2040.fifo.push_nb(FIFO_DISPLAY_UPDATE);
    }
  }
}

/* --- CALLBACKS --- */
void set_report_callback(uint8_t report_id, hid_report_type_t report_type, uint8_t const *buffer, uint16_t bufsize) {
  if (report_type == HID_REPORT_TYPE_OUTPUT && bufsize > 0 && dev_addr_keyboard != 0) {
    uint8_t led_state = buffer[0];
    tuh_hid_set_report(dev_addr_keyboard, instance_keyboard, 0, HID_REPORT_TYPE_OUTPUT, &led_state, 1);
    digitalWrite(LED_BUILTIN, (led_state & KEYBOARD_LED_CAPSLOCK) ? HIGH : LOW);
  }
}

extern "C" {
  void tuh_hid_mount_cb(uint8_t dev_addr, uint8_t instance, uint8_t const *desc_report, uint16_t desc_len) {
    tuh_hid_receive_report(dev_addr, instance);
    if (tuh_hid_interface_protocol(dev_addr, instance) == HID_ITF_PROTOCOL_KEYBOARD) {
      dev_addr_keyboard = dev_addr;
      instance_keyboard = instance;
    }
  }

  void tuh_hid_report_received_cb(uint8_t dev_addr, uint8_t instance, uint8_t const *report, uint16_t len) {
    static unsigned long last_kbd_time = 0;
    unsigned long now = millis();

    if (len == sizeof(hid_keyboard_report_t)) {
      if (now - last_kbd_time < 5) {
        tuh_hid_receive_report(dev_addr, instance);
        return;
      }
      last_kbd_time = now;

      hid_keyboard_report_t const *kbd_report = (hid_keyboard_report_t const *)report;
      process_kbd_report(kbd_report);

      hid_keyboard_report_t remapped;
      remap_key(kbd_report, &remapped);

      if (usb_hid.ready()) usb_hid.sendReport(1, &remapped, sizeof(hid_keyboard_report_t));
    }
    else if (len == 3 && report[0] == 0x03) {
      if (now - last_volume_time > 50) {
        int delta = 0;
        if (report[1] == 0xE9) delta = 2;
        else if (report[1] == 0xEA) delta = -2;

        if (delta != 0) {
          int temp_vol = g_volume + delta;
          if (temp_vol > 100) temp_vol = 100;
          if (temp_vol < 0) temp_vol = 0;
          if (temp_vol != g_volume) {
            g_volume = temp_vol;
            last_volume_time = now;
            rp2040.fifo.push_nb(FIFO_DISPLAY_UPDATE);
          }
        }
      }

      uint8_t media_data[2] = {report[1], report[2]};
      if (usb_hid.ready()) usb_hid.sendReport(2, media_data, 2);
    }

    tuh_hid_receive_report(dev_addr, instance);
  }
}