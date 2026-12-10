#include "tug_ui.h"
#include "battery.h"

#if defined(USE_LVGL) && (defined(USE_ESP32) || defined(USE_HOST))

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <utility>

#include "esphome/components/network/util.h"
#include "esphome/components/runtime_image/runtime_image.h"
#include "esphome/core/application.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

namespace esphome::tug_logger {

// Material Design Icons glyphs in UTF-8, from bold_28's extras: Wi-Fi joined, joining and off
static constexpr const char *ICON_WIFI = "\U000F05A9";
static constexpr const char *ICON_WIFI_JOINING = "\U000F16C7";
static constexpr const char *ICON_WIFI_OFF = "\U000F05AA";
// The Wi-Fi list: signal from one bar to four, and a network that needs a password
static constexpr const char *ICON_SIGNAL_1 = "\U000F091F";
static constexpr const char *ICON_SIGNAL_2 = "\U000F0922";
static constexpr const char *ICON_SIGNAL_3 = "\U000F0925";
static constexpr const char *ICON_SIGNAL_4 = "\U000F0928";
static constexpr const char *ICON_LOCK = "\U000F033E";
// A known network the latest scan didn't find
static constexpr const char *ICON_NOT_IN_RANGE = "\U000F092E";
// A network from the club's list in the Worker
static constexpr const char *ICON_CLUB = "\U000F09EE";

ESPHOME_LOG_TAG(TAG, "tug_ui");

static constexpr uint32_t COLOR_NORMAL = 0x202020;
static constexpr uint32_t COLOR_WARNING = 0xB02020;
// The Wi-Fi component takes a command on its next loop, so the list is read again on the second tick after one
static constexpr uint8_t WIFI_LIST_REFRESH_TICKS = 2;
// The most of a network's name that the status bar shows
static constexpr size_t STATUS_SSID_LENGTH = 12;
// The most a pilot can enter as a release height
static constexpr long MAX_ENTERED_ALTITUDE_FT = 20000;

// What the altimeter read at release: the height above the field the tow launched from, plus its elevation
static int32_t altitude_ft(const TowRecord &record) {
  return record.max_height_ft + int32_t(std::lround(record.field_elevation_ft));
}
// How long the Refuelled button waits for its second press
static constexpr uint8_t REFUEL_ARMED_TICKS = 5;
static constexpr const char *DISCARD_REFUSED_TEXT = "Discard refused";
// How long the Shut down button waits for its second press
static constexpr uint8_t SHUTDOWN_ARMED_TICKS = 5;
// How long the splash shows, from when the card has been read, and at most if it never is
static constexpr uint8_t SPLASH_SHOW_TICKS = 6;
static constexpr uint8_t SPLASH_WAIT_TICKS = 12;
// Sized for the width of the display
static constexpr int SPLASH_LOGO_WIDTH_PERCENT = 80;
static constexpr size_t LOGO_MAX_BYTES = 1024 * 1024;

static const char *const FIELD_TITLES[] = {"Glider", "Pilot 1", "Pilot 2", "Tug pilot", "Tug"};

// A short formatted text on the stack; these run every second
struct Text {
  char text[192];
  explicit Text(const char *format, ...) __attribute__((format(printf, 2, 3))) {
    va_list args;
    va_start(args, format);
    vsnprintf(this->text, sizeof(this->text), format, args);
    va_end(args);
  }
};

static std::string &field_of(TowDetails &details, TowField field) {
  switch (field) {
    case TowField::TOW_FIELD_GLIDER:
      return details.glider_registration;
    case TowField::TOW_FIELD_PILOT_1:
      return details.glider_pilot_1;
    case TowField::TOW_FIELD_PILOT_2:
      return details.glider_pilot_2;
    case TowField::TOW_FIELD_TUG:
      return details.tug_registration;
    default:
      return details.tug_pilot;
  }
}

// The value of a field: the buttons have the field's name in a label of its own
static const char *field_text(const TowDetails &details, TowField field) {
  const std::string &value = field_of(const_cast<TowDetails &>(details), field);
  return value.empty() ? "-" : value.c_str();
}

static std::string trimmed(const std::string &text) {
  const size_t start = text.find_first_not_of(" \t");
  if (start == std::string::npos)
    return "";
  return text.substr(start, text.find_last_not_of(" \t") - start + 1);
}

// Each row owns its callbacks, for as long as the row exists
struct RowActions {
  std::function<void()> on_click;
};

static void row_event(lv_event_t *event) {
  auto *actions = static_cast<RowActions *>(lv_event_get_user_data(event));
  switch (lv_event_get_code(event)) {
    case LV_EVENT_DELETE:
      delete actions;
      break;
    case LV_EVENT_CLICKED:
      if (actions->on_click)
        actions->on_click();
      break;
    default:
      break;
  }
}

static void set_hidden(lv_obj_t *obj, bool hidden) {
  if (hidden) {
    lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
  } else {
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
  }
}

void TugUi::add_row_(lv_obj_t *list, const std::string &text, std::function<void()> on_click) {
  lv_obj_t *button = lv_button_create(list);
  lv_obj_set_width(button, lv_pct(100));
  lv_obj_set_height(button, this->w_.row_height);
  lv_obj_t *label = lv_label_create(button);
  lv_label_set_text(label, text.c_str());
  lv_label_set_long_mode(label, LV_LABEL_LONG_DOT);
  lv_obj_set_style_text_color(button, this->dark_mode_ ? lv_color_black() : lv_color_white(), LV_PART_MAIN);
  lv_obj_set_width(label, lv_pct(100));
  lv_obj_center(label);
  auto *actions = new RowActions{std::move(on_click)};  // NOLINT
  lv_obj_add_event_cb(button, row_event, LV_EVENT_ALL, actions);
}

void TugUi::bind(TugLogger *logger, const TugUiWidgets &widgets) {
  this->logger_ = logger;
  this->w_ = widgets;
  lv_obj_add_event_cb(
      widgets.picker_text,
      [](lv_event_t *event) { static_cast<TugUi *>(lv_event_get_user_data(event))->picker_text_changed(); },
      LV_EVENT_VALUE_CHANGED, this);
  // The rows are added at run time, so the configuration cannot give these a layout
  for (lv_obj_t *list : {widgets.picker_list, widgets.review_list, widgets.wifi_list}) {
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(list, 8, LV_PART_MAIN);
  }
  this->splash_ticks_ = SPLASH_WAIT_TICKS;
  this->refresh();
}

// Black on the buttons in dark mode, which the theme leaves white
static lv_obj_tree_walk_res_t set_button_text(lv_obj_t *obj, void *user_data) {
  if (lv_obj_check_type(obj, &lv_button_class))
    lv_obj_set_style_text_color(obj, *static_cast<lv_color_t *>(user_data), LV_PART_MAIN);
  return LV_OBJ_TREE_WALK_NEXT;
}

void TugUi::set_dark_mode(bool dark) {
  this->dark_mode_ = dark;
  lv_obj_t *screen = lv_screen_active();
  // Initialising the default theme again rebuilds its styles, and refreshes every object that uses them
  lv_theme_default_init(lv_obj_get_display(screen), lv_theme_get_color_primary(screen),
                        lv_theme_get_color_secondary(screen), dark, lv_theme_get_font_normal(screen));
#ifdef USE_TUG_LOGGER_SKYECHO
  if (this->w_.traffic != nullptr)
    this->w_.traffic->refresh_colors();
#endif
  lv_color_t button_text = dark ? lv_color_black() : lv_color_white();
  for (lvgl::LvPageType *page : {this->w_.ground_page, this->w_.flight_page, this->w_.picker_page, this->w_.review_page,
                                 this->w_.tow_page, this->w_.settings_page})
    lv_obj_tree_walk(page->obj, set_button_text, &button_text);
  lv_label_set_text(this->w_.theme_label, dark ? "Dark mode: on" : "Dark mode: off");
}

void TugUi::show_(lvgl::LvPageType *page) { this->w_.lvgl->show_page(page->index, LV_SCREEN_LOAD_ANIM_NONE, 0); }

void TugUi::set_status_() {
  auto *logger = this->logger_;
  // Three rows, which the label is sized for: the tug and the links, with the time beside them, then the day's counts,
  // then anything wrong
  lv_label_set_text(this->w_.status_time, logger->clock_text().c_str());
  // The tug in use first, as the pilot may have changed it
  std::string status = logger->tug_registration();
  if (!status.empty())
    status += "   ";
  switch (logger->gps_source()) {
    case GpsSource::GPS_SOURCE_SKYECHO:
      status += "GPS SkyEcho";
      break;
    case GpsSource::GPS_SOURCE_NMEA:
      status += "GPS NMEA";
      break;
    default:
      status += "NO GPS";
      break;
  }
  // The network in use, by name; a long name is cut so the row still fits
  std::string ssid;
  bool joining = false;
#ifdef USE_TUG_LOGGER_WIFI_NETWORKS
  if (auto *networks = logger->get_wifi_networks(); networks != nullptr) {
    const wifi_networks::Status wifi = networks->get_status();
    ssid = wifi.ssid;
    joining = wifi.state == wifi_networks::WifiState::WIFI_STATE_CONNECTING;
  }
#endif
  if (ssid.size() > STATUS_SSID_LENGTH)
    ssid = ssid.substr(0, STATUS_SSID_LENGTH - 1) + "~";
  if (network::is_connected()) {
    status += std::string("   ") + ICON_WIFI + " " +
              (ssid.empty() ? std::string(logger->on_skyecho_network() ? "SkyEcho" : "on") : ssid);
  } else {
    status += std::string("   ") + (joining ? ICON_WIFI_JOINING : ICON_WIFI_OFF);
  }
  // On external power the battery reads its charging voltage, which says little about its charge: a charging icon then
  const int battery = battery_percent(logger->battery_voltage());
  const bool charging = logger->external_power();
  if (battery >= 0) {
    status += "   ";
    status += battery_icon(battery, charging, BATTERY_LOW_PERCENT);
    status += Text(" %d%%", battery).text;
  }
  const uint32_t flight = logger->flight_today_s(), fuel = logger->since_refuel_s();
  status += Text("\nTows %u   Flight %u:%02u   Fuel %u:%02u   Queued %zu", unsigned(logger->tows_today()),
                 unsigned(flight / 3600), unsigned(flight % 3600 / 60), unsigned(fuel / 3600),
                 unsigned(fuel % 3600 / 60), logger->queued_count())
                .text;
  std::string problems;
  if (!logger->card_ok()) {
    problems += "NO SD CARD   ";
  } else if (!logger->has_provisioning()) {
    problems += "NO TUG FILE   ";
  }
  if (logger->failed_count() != 0)
    problems += Text("%zu REFUSED   ", logger->failed_count()).text;
  if (logger->relay_on_other_site())
    problems += "RELAY ON OTHER SITE   ";
  if (logger->flight_data_lost())
    problems += "GPS LOST   ";
  if (battery >= 0 && battery < BATTERY_LOW_PERCENT && !charging)
    problems += Text("BATTERY LOW %d%%   ", battery).text;
  const bool warning = !problems.empty();
  status += "\n" + problems;
  lv_label_set_text(this->w_.status, status.c_str());
  lv_obj_set_style_bg_color(this->w_.status, lv_color_hex(warning ? COLOR_WARNING : COLOR_NORMAL), LV_PART_MAIN);
}

void TugUi::refresh_next_() {
  const TowDetails &details = this->logger_->next_details();
  for (size_t i = 0; i != TOW_FIELD_COUNT; i++)
    lv_label_set_text(this->w_.next_fields[i], field_text(details, TowField(i)));
  lv_label_set_text(this->w_.next_fields[size_t(TowField::TOW_FIELD_TUG_PILOT)],
                    this->tug_pilot_text_(details, this->logger_->tug_registration()).c_str());
}

std::string TugUi::tug_pilot_text_(const TowDetails &details, const std::string &tug) {
  std::string text = field_text(details, TowField::TOW_FIELD_TUG_PILOT);
  if (!tug.empty() && strcasecmp(tug.c_str(), this->logger_->provisioning().tug_registration.c_str()) != 0)
    text += "  (" + tug + ")";
  return text;
}

std::string TugUi::picker_tug_() {
  if (this->mode_ == PickerMode::PICKER_MODE_TOW) {
    TowRecord record;
    if (this->current_tow_(record) && !record.details.tug_registration.empty())
      return record.details.tug_registration;
    return this->logger_->provisioning().tug_registration;
  }
  return this->logger_->tug_registration();
}

void TugUi::refresh() {
  if (this->logger_ == nullptr)
    return;
  auto *logger = this->logger_;
  if (this->splash_active_)
    this->refresh_splash_();
  this->set_status_();
  this->refresh_next_();
  lv_label_set_text(this->w_.review_count, Text("To review: %zu", logger->review_count()).text);
  if (logger->is_flying()) {
    const uint32_t elapsed = logger->flight_elapsed_s();
    lv_label_set_text(this->w_.flight_height, Text("%d ft", int(logger->current_altitude_ft())).text);
    lv_label_set_text(this->w_.flight_elapsed, Text("%u:%02u", unsigned(elapsed / 60), unsigned(elapsed % 60)).text);
    const std::string &glider = logger->flight_details().glider_registration;
    lv_label_set_text(this->w_.flight_info, glider.empty() ? "" : glider.c_str());
  }
  if (this->wifi_list_refresh_ticks_ != 0 && --this->wifi_list_refresh_ticks_ == 0)
    this->fill_wifi_list_();
  if (lv_screen_active() == this->w_.settings_page->obj)
    this->refresh_settings_();
  this->refresh_update_notice_();
  if (this->refuel_armed_ticks_ != 0 && --this->refuel_armed_ticks_ == 0)
    lv_label_set_text(this->w_.refuel_label, "Refuelled");
  if (this->discard_refused_armed_ticks_ != 0 && --this->discard_refused_armed_ticks_ == 0)
    lv_label_set_text(this->w_.discard_refused_label, DISCARD_REFUSED_TEXT);
  if (this->shutdown_armed_ticks_ != 0 && --this->shutdown_armed_ticks_ == 0)
    lv_label_set_text(this->w_.shutdown_label, "Shut down");
}

void TugUi::refresh_splash_() {
  if (!this->splash_loaded_ && this->logger_->has_provisioning()) {
    this->splash_loaded_ = true;
    lv_label_set_text(this->w_.splash_name, this->logger_->provisioning().organisation.c_str());
    this->load_logo_();
    // The logo alone; the organisation's name only stands in for a missing logo
    if (this->logo_ != nullptr)
      lv_obj_add_flag(this->w_.splash_name, LV_OBJ_FLAG_HIDDEN);
    this->splash_ticks_ = SPLASH_SHOW_TICKS;
  }
  if (this->splash_ticks_ != 0 && --this->splash_ticks_ != 0 && !this->logger_->is_flying())
    return;
  this->splash_active_ = false;
  lv_obj_remove_flag(this->w_.status, LV_OBJ_FLAG_HIDDEN);
  lv_obj_remove_flag(this->w_.status_time, LV_OBJ_FLAG_HIDDEN);
  // A takeoff has already shown its page
  if (!this->logger_->is_flying())
    this->show_(this->w_.ground_page);
}

void TugUi::load_logo_() {
  const std::string path = this->logger_->card_path() + "/logo.png";
  FILE *file = fopen(path.c_str(), "rb");
  if (file == nullptr) {
    ESP_LOGI(TAG, "No %s for the splash screen", path.c_str());
    return;
  }
  fseek(file, 0, SEEK_END);
  const long length = ftell(file);
  rewind(file);
  RAMAllocator<uint8_t> allocator;
  uint8_t *data = length > 0 && size_t(length) <= LOGO_MAX_BYTES ? allocator.allocate(length) : nullptr;
  if (data == nullptr) {
    ESP_LOGW(TAG, "%s is too big, or empty", path.c_str());
    fclose(file);
    return;
  }
  const size_t size = fread(data, 1, length, file);
  fclose(file);
  auto *logo = new runtime_image::RuntimeImage(runtime_image::PNG, image::IMAGE_TYPE_RGB565,  // NOLINT
                                               image::TRANSPARENCY_ALPHA_CHANNEL);
  bool good = logo->begin_decode(size, runtime_image::PNG);
  size_t offset = 0;
  // The decoder works for a limited time per call
  for (int stuck = 0; good && offset != size && stuck != 100;) {
    const int consumed = logo->feed_data(data + offset, size - offset);
    if (consumed < 0) {
      good = false;
    } else if (consumed == 0) {
      stuck++;
    } else {
      offset += consumed;
      stuck = 0;
    }
  }
  good = good && offset == size && logo->end_decode() && logo->get_width() > 0;
  allocator.deallocate(data, length);
  if (!good) {
    ESP_LOGW(TAG, "%s could not be read as a PNG", path.c_str());
    logo->abort_decode();
    delete logo;  // NOLINT
    return;
  }
  this->logo_ = logo;
  lv_obj_t *image = lv_image_create(this->w_.splash_box);
  lv_obj_move_to_index(image, 0);
  lv_image_set_src(image, logo->get_lv_image_dsc());
  const int width = lv_display_get_horizontal_resolution(nullptr) * SPLASH_LOGO_WIDTH_PERCENT / 100;
  lv_obj_set_size(image, width, width * logo->get_height() / logo->get_width());
  lv_image_set_inner_align(image, LV_IMAGE_ALIGN_STRETCH);
}

void TugUi::edit_next(TowField field) { this->open_picker_(PickerMode::PICKER_MODE_NEXT, field); }
void TugUi::edit_tow(TowField field) { this->open_picker_(PickerMode::PICKER_MODE_TOW, field); }

void TugUi::edit_tow_height() {
  TowRecord record;
  if (!this->current_tow_(record))
    return;
  this->mode_ = PickerMode::PICKER_MODE_HEIGHT;
  this->picker_names_.clear();
  this->picker_initial_.clear();
  this->picker_filter_.clear();
  lv_obj_clean(this->w_.picker_list);
  lv_label_set_text(this->w_.picker_title, "Release altitude, feet MSL");
  lv_textarea_set_text(this->w_.picker_text, Text("%d", int(altitude_ft(record))).text);
  lv_keyboard_set_mode(this->w_.picker_keyboard, LV_KEYBOARD_MODE_NUMBER);
  this->show_(this->w_.picker_page);
}

void TugUi::open_picker_(PickerMode mode, TowField field) {
  this->mode_ = mode;
  this->field_ = field;
  std::string value;
  if (field == TowField::TOW_FIELD_TUG) {
    if (mode == PickerMode::PICKER_MODE_TOW) {
      TowRecord record;
      if (!this->current_tow_(record))
        return;
    }
    value = this->picker_tug_();
  } else if (mode == PickerMode::PICKER_MODE_NEXT) {
    value = field_of(this->logger_->next_details(), field);
  } else if (mode == PickerMode::PICKER_MODE_TOW) {
    TowRecord record;
    if (!this->current_tow_(record))
      return;
    value = field_of(record.details, field);
  }
  lv_obj_clean(this->w_.picker_list);
  if (mode == PickerMode::PICKER_MODE_WIFI_PASSWORD) {
    lv_label_set_text(this->w_.picker_title, ("Password for " + this->wifi_ssid_).c_str());
  } else {
    lv_label_set_text(this->w_.picker_title, FIELD_TITLES[size_t(field)]);
    if (field == TowField::TOW_FIELD_TUG) {
      // The tug file's tug is always on the list
      this->picker_names_ = this->logger_->store().recent_tugs();
      const std::string &own = this->logger_->provisioning().tug_registration;
      if (!own.empty() &&
          std::find(this->picker_names_.begin(), this->picker_names_.end(), own) == this->picker_names_.end())
        this->picker_names_.insert(this->picker_names_.begin(), own);
    } else {
      this->picker_names_ = field == TowField::TOW_FIELD_GLIDER ? this->logger_->store().recent_gliders()
                                                                : this->logger_->store().recent_pilots();
    }
  }
  this->picker_initial_ = value;
  this->picker_filter_.clear();
  this->delete_armed_.clear();
  this->fill_picker_();
  lv_textarea_set_text(this->w_.picker_text, value.c_str());
  const bool registration = mode != PickerMode::PICKER_MODE_WIFI_PASSWORD &&
                            (field == TowField::TOW_FIELD_GLIDER || field == TowField::TOW_FIELD_TUG);
  lv_keyboard_set_mode(this->w_.picker_keyboard,
                       registration ? LV_KEYBOARD_MODE_TEXT_UPPER : LV_KEYBOARD_MODE_TEXT_LOWER);
  this->picker_text_changed();
  this->show_(this->w_.picker_page);
}

// True if the name, or a word in it, starts with what was typed, ignoring case: "da" finds "Dan" and "Sam Davis"
static bool name_matches(const std::string &name, const std::string &typed) {
  if (typed.empty())
    return true;
  for (size_t start = 0; start < name.size();) {
    if (strncasecmp(name.c_str() + start, typed.c_str(), typed.size()) == 0)
      return true;
    const size_t space = name.find(' ', start);
    if (space == std::string::npos)
      break;
    start = space + 1;
  }
  return false;
}

void TugUi::fill_picker_() {
  lv_obj_clean(this->w_.picker_list);
  // The tug pilot's picker also changes the tug
  if (this->field_ == TowField::TOW_FIELD_TUG_PILOT && this->picker_filter_.empty()) {
    this->add_row_(this->w_.picker_list, "Tug " + this->picker_tug_() + ": change", [this]() {
      // Not from inside this row's own event: the list it is in is rebuilt
      lv_async_call(
          [](void *ui) {
            auto *self = static_cast<TugUi *>(ui);
            self->open_picker_(self->mode_, TowField::TOW_FIELD_TUG);
          },
          this);
    });
  }
  for (const std::string &name : this->picker_names_) {
    if (name_matches(name, this->picker_filter_))
      this->add_name_row_(name);
  }
}

// A name, with a button at its end that takes it off the list on a second press
void TugUi::add_name_row_(const std::string &name) {
  this->add_row_(this->w_.picker_list, name, [this, name]() { this->accept_(name); });
  this->add_delete_button_(this->w_.picker_list, this->delete_armed_ == name, [this, name]() {
    if (this->delete_armed_ != name) {
      this->delete_armed_ = name;
    } else {
      this->delete_armed_.clear();
      this->logger_->store().forget_name(
          this->field_ == TowField::TOW_FIELD_GLIDER ? TowStore::NameList::NAME_LIST_GLIDERS
          : this->field_ == TowField::TOW_FIELD_TUG  ? TowStore::NameList::NAME_LIST_TUGS
                                                     : TowStore::NameList::NAME_LIST_PILOTS,
          name);
      this->picker_names_.erase(std::remove(this->picker_names_.begin(), this->picker_names_.end(), name),
                                this->picker_names_.end());
    }
    // Not from inside this button's own event: the list it is in is rebuilt
    lv_async_call([](void *ui) { static_cast<TugUi *>(ui)->fill_picker_(); }, this);
  });
}

void TugUi::add_delete_button_(lv_obj_t *list, bool armed, std::function<void()> on_press) {
  lv_obj_t *row = lv_obj_get_child(list, -1);
  lv_obj_t *label = lv_obj_get_child(row, 0);
  const int32_t button_width = this->w_.row_height * 2;
  lv_obj_set_width(label, lv_pct(100));
  lv_obj_set_style_pad_right(row, button_width + 8, LV_PART_MAIN);
  lv_obj_t *remove = lv_button_create(row);
  lv_obj_set_size(remove, button_width, this->w_.row_height - 12);
  lv_obj_align(remove, LV_ALIGN_RIGHT_MID, button_width + 4, 0);
  lv_obj_add_flag(remove, LV_OBJ_FLAG_IGNORE_LAYOUT);
  lv_obj_set_style_bg_color(remove, lv_color_hex(armed ? COLOR_WARNING : 0x808080), LV_PART_MAIN);
  lv_obj_t *text = lv_label_create(remove);
  lv_label_set_text(text, armed ? "Remove?" : "X");
  lv_obj_set_style_text_color(text, lv_color_white(), LV_PART_MAIN);
  lv_obj_center(text);
  auto *actions = new RowActions{std::move(on_press)};  // NOLINT
  lv_obj_add_event_cb(remove, row_event, LV_EVENT_ALL, actions);
}

void TugUi::picker_text_changed() {
  if (this->mode_ == PickerMode::PICKER_MODE_WIFI_PASSWORD || this->mode_ == PickerMode::PICKER_MODE_HEIGHT)
    return;
  // Filtered once the pilot types: the name the picker opened with shows the whole list
  const char *typed = lv_textarea_get_text(this->w_.picker_text);
  const std::string filter = this->picker_initial_ == typed ? std::string() : std::string(typed);
  if (filter != this->picker_filter_) {
    this->picker_filter_ = filter;
    this->delete_armed_.clear();
    this->fill_picker_();
  }
  // Registrations stay in capitals
  if (this->field_ == TowField::TOW_FIELD_GLIDER || this->field_ == TowField::TOW_FIELD_TUG)
    return;
  // Leave the keyboard alone on the number and symbol pages
  const lv_keyboard_mode_t mode = lv_keyboard_get_mode(this->w_.picker_keyboard);
  if (mode != LV_KEYBOARD_MODE_TEXT_UPPER && mode != LV_KEYBOARD_MODE_TEXT_LOWER)
    return;
  // A name's capitals, as capital_case() gives them when the name is accepted
  const char *text = lv_textarea_get_text(this->w_.picker_text);
  const size_t length = strlen(text);
  const char last = length != 0 ? text[length - 1] : ' ';
  const lv_keyboard_mode_t wanted =
      last == ' ' || last == '-' || last == '\'' ? LV_KEYBOARD_MODE_TEXT_UPPER : LV_KEYBOARD_MODE_TEXT_LOWER;
  if (mode != wanted)
    lv_keyboard_set_mode(this->w_.picker_keyboard, wanted);
}

void TugUi::picker_done() { this->accept_(lv_textarea_get_text(this->w_.picker_text)); }

void TugUi::picker_cancel() {
  if (this->mode_ == PickerMode::PICKER_MODE_TOW || this->mode_ == PickerMode::PICKER_MODE_HEIGHT) {
    this->open_tow_(this->tow_id_);
  } else if (this->mode_ == PickerMode::PICKER_MODE_WIFI_PASSWORD) {
    this->show_(this->w_.settings_page);
  } else {
    this->back_to_ground();
  }
}

void TugUi::accept_(const std::string &entered) {
  if (this->mode_ == PickerMode::PICKER_MODE_WIFI_PASSWORD) {
    // Done on an empty box must not replace a saved password
    if (entered.empty()) {
      this->picker_cancel();
      return;
    }
#ifdef USE_TUG_LOGGER_WIFI_NETWORKS
    if (auto *networks = this->logger_->get_wifi_networks(); networks != nullptr) {
      networks->connect(this->wifi_ssid_.c_str(), entered.c_str());
      // Saved, but the choice of network stays automatic, so a SkyEcho still comes first
      networks->set_automatic();
    }
#endif
    lv_textarea_set_text(this->w_.picker_text, "");
    this->show_settings();
    this->wifi_list_refresh_ticks_ = WIFI_LIST_REFRESH_TICKS;
    return;
  }
  if (this->mode_ == PickerMode::PICKER_MODE_HEIGHT) {
    const std::string text = trimmed(entered);
    char *end = nullptr;
    // Entered as the altimeter read it, and kept as a height above the field
    const long altitude = strtol(text.c_str(), &end, 10);
    TowRecord record;
    const bool found = this->current_tow_(record);
    const int32_t height = int32_t(altitude) - int32_t(std::lround(record.field_elevation_ft));
    const bool valid = found && !text.empty() && *end == 0 && height >= 0 && altitude <= MAX_ENTERED_ALTITUDE_FT;
    if (valid)
      this->logger_->store().update_height(this->tow_id_, height);
    this->open_tow_(this->tow_id_);
    if (!valid)
      lv_label_set_text(this->w_.tow_message, "Enter the release altitude in whole feet MSL");
    return;
  }
  std::string value = trimmed(entered);
  if (this->field_ == TowField::TOW_FIELD_GLIDER || this->field_ == TowField::TOW_FIELD_TUG) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return std::toupper(c); });
  } else {
    value = capital_case(value);
  }
  // A tug can't be blank: Done on an empty box keeps the one there was
  if (this->field_ == TowField::TOW_FIELD_TUG && value.empty()) {
    this->picker_cancel();
    return;
  }
  if (this->mode_ == PickerMode::PICKER_MODE_NEXT && this->field_ == TowField::TOW_FIELD_TUG) {
    this->logger_->set_tug_registration(value);
    this->back_to_ground();
    return;
  }
  if (this->mode_ == PickerMode::PICKER_MODE_NEXT) {
    field_of(this->logger_->next_details(), this->field_) = value;
    this->logger_->next_details_changed();
    this->back_to_ground();
    return;
  }
  TowRecord record;
  if (this->current_tow_(record)) {
    field_of(record.details, this->field_) = value;
    this->logger_->store().update_details(record.id, record.details);
  }
  this->open_tow_(this->tow_id_);
}

bool TugUi::current_tow_(TowRecord &record) {
  for (const TowRecord &candidate : this->logger_->store().review_list()) {
    if (candidate.id == this->tow_id_) {
      record = candidate;
      return true;
    }
  }
  return false;
}

void TugUi::show_review() {
  lv_obj_clean(this->w_.review_list);
  for (const TowRecord &record : this->logger_->store().review_list()) {
    const std::string when = record.launch != 0 ? local_time_text(record.launch).substr(11, 5) : "time unknown";
    const std::string glider =
        record.details.glider_registration.empty() ? "no glider" : record.details.glider_registration;
    const uint32_t id = record.id;
    this->add_row_(this->w_.review_list,
                   Text("%s   %s   %d ft%s   %u min", when.c_str(), glider.c_str(), int(altitude_ft(record)),
                        record.approximate ? " approx" : "", unsigned(record.duration_s / 60))
                       .text,
                   [this, id]() { this->open_tow_(id); });
  }
  this->show_(this->w_.review_page);
}

void TugUi::open_tow_(uint32_t id) {
  this->tow_id_ = id;
  this->discard_armed_ = false;
  lv_label_set_text(this->w_.discard_label, "Not a tow");
  lv_label_set_text(this->w_.tow_message, "");
  this->refresh_tow_();
  this->show_(this->w_.tow_page);
}

void TugUi::refresh_tow_() {
  TowRecord record;
  if (!this->current_tow_(record))
    return;
  const std::string when = record.launch != 0 ? local_time_text(record.launch) : "time unknown";
  lv_label_set_text(this->w_.tow_info, Text("%s\nClimb %u:%02u   Flight %u:%02u", when.c_str(),
                                            unsigned(record.climb_s / 60), unsigned(record.climb_s % 60),
                                            unsigned(record.duration_s / 60), unsigned(record.duration_s % 60))
                                           .text);
  lv_label_set_text(this->w_.tow_height, Text("%d ft MSL%s", int(altitude_ft(record)),
                                              record.height_entered ? " (entered)"
                                              : record.approximate  ? " (approx)"
                                                                    : "")
                                             .text);
  for (size_t i = 0; i != TOW_FIELD_COUNT; i++)
    lv_label_set_text(this->w_.tow_fields[i], field_text(record.details, TowField(i)));
  lv_label_set_text(this->w_.tow_fields[size_t(TowField::TOW_FIELD_TUG_PILOT)],
                    this->tug_pilot_text_(record.details, record.details.tug_registration).c_str());
}

void TugUi::confirm_tow() {
  TowRecord record;
  const bool found = this->current_tow_(record);
  switch (this->logger_->confirm(this->tow_id_)) {
    case ConfirmResult::CONFIRM_RESULT_OK:
      if (found)
        this->logger_->store().remember(record.details);
      this->show_review();
      return;
    case ConfirmResult::CONFIRM_RESULT_NO_GLIDER:
      lv_label_set_text(this->w_.tow_message, "Enter the glider first");
      return;
    case ConfirmResult::CONFIRM_RESULT_NO_TIME:
      lv_label_set_text(this->w_.tow_message, "The launch time is unknown, so this tow can't be sent");
      return;
    case ConfirmResult::CONFIRM_RESULT_NO_TUG:
      lv_label_set_text(this->w_.tow_message, "No tug file on the SD card");
      return;
    default:
      lv_label_set_text(this->w_.tow_message, "Could not write to the SD card");
      return;
  }
}

void TugUi::discard_tow() {
  if (!this->discard_armed_) {
    this->discard_armed_ = true;
    lv_label_set_text(this->w_.discard_label, "Press again to remove");
    return;
  }
  TowRecord record;
  if (this->current_tow_(record))
    this->logger_->discard(record);
  this->show_review();
}

void TugUi::resend_refused() {
  this->logger_->resend_failed_tows();
  this->refresh_settings_();
}

void TugUi::discard_refused() {
  if (this->discard_refused_armed_ticks_ == 0) {
    this->discard_refused_armed_ticks_ = REFUEL_ARMED_TICKS;
    lv_label_set_text(this->w_.discard_refused_label, "Confirm?");
    return;
  }
  this->discard_refused_armed_ticks_ = 0;
  lv_label_set_text(this->w_.discard_refused_label, DISCARD_REFUSED_TEXT);
  this->logger_->discard_failed_tows();
  this->refresh_settings_();
}

void TugUi::mark_refuelled() {
  if (this->refuel_armed_ticks_ == 0) {
    this->refuel_armed_ticks_ = REFUEL_ARMED_TICKS;
    lv_label_set_text(this->w_.refuel_label, "Confirm?");
    return;
  }
  this->refuel_armed_ticks_ = 0;
  lv_label_set_text(this->w_.refuel_label, "Refuelled");
  this->logger_->mark_refuelled();
  this->set_status_();
}

bool TugUi::confirm_shutdown() {
  if (this->shutdown_armed_ticks_ == 0) {
    this->shutdown_armed_ticks_ = SHUTDOWN_ARMED_TICKS;
    lv_label_set_text(this->w_.shutdown_label, "Confirm?");
    return false;
  }
  this->shutdown_armed_ticks_ = 0;
  lv_label_set_text(this->w_.shutdown_label, "Shut down");
  return true;
}

void TugUi::back_to_ground() {
  this->refresh();
  this->show_(this->w_.ground_page);
}

void TugUi::show_traffic() {
  this->refresh();
  this->show_(this->w_.flight_page);
}

std::string TugUi::wifi_text_() {
#ifdef USE_TUG_LOGGER_WIFI_NETWORKS
  if (auto *networks = this->logger_->get_wifi_networks(); networks != nullptr) {
    const wifi_networks::Status status = networks->get_status();
    switch (status.state) {
      case wifi_networks::WifiState::WIFI_STATE_CONNECTING:
        return status.ssid[0] != 0 ? std::string("Wi-Fi: joining ") + status.ssid + "..." : "Wi-Fi: joining...";
      case wifi_networks::WifiState::WIFI_STATE_CONNECTED:
        return std::string("Wi-Fi: ") + status.ssid + ", " + status.ip;
      default:
        return "Wi-Fi: off";
    }
  }
#endif
  return network::is_connected() ? "Wi-Fi: on" : "Wi-Fi: off";
}

// Kept up to date while the page shows
void TugUi::refresh_settings_() {
  const Provisioning &settings = this->logger_->provisioning();
  std::string info;
  if (this->logger_->has_provisioning()) {
    const std::string &tug = this->logger_->tug_registration();
    info = (tug == settings.tug_registration ? tug : tug + " (tug file " + settings.tug_registration + ")") + "   " +
           settings.organisation + Text("\nField elevation %.0f ft", settings.field_elevation_ft).text;
  } else {
    info = "No tug.json on the SD card";
  }
  const size_t refused = this->logger_->failed_count();
  info += Text("\nQueued %zu, refused %zu", this->logger_->queued_count(), refused).text;
  if (refused != 0) {
    lv_obj_remove_flag(this->w_.resend_button, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(this->w_.discard_refused_button, LV_OBJ_FLAG_HIDDEN);
  } else {
    lv_obj_add_flag(this->w_.resend_button, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(this->w_.discard_refused_button, LV_OBJ_FLAG_HIDDEN);
  }
  if (this->logger_->relay_on_other_site())
    info += "\nRelay set up for another site: set it up from this site's Admin";
  const std::string wifi = this->wifi_text_();
  info += "\n" + wifi;
  info += "\nFirmware built " + local_time_text(App.get_build_time());
  const FirmwareState state = this->logger_->firmware_state();
  const char *button = "Check for update";
  if (state == FirmwareState::FIRMWARE_STATE_CHECKING) {
    info += "\nChecking for an update...";
    button = "Checking...";
  } else if (state != FirmwareState::FIRMWARE_STATE_IDLE) {
    info += "\n" + this->logger_->firmware_offer().message;
    if (state == FirmwareState::FIRMWARE_STATE_AVAILABLE)
      button = "Install update";
  } else if (this->logger_->update_notice().available) {
    // Found by the tug's own check: installing starts with a check over the internet, which fetches the link
    info += "\nNew firmware available: connect to Wi-Fi with internet, then check for it";
  }
  if (strcmp(lv_label_get_text(this->w_.settings_info), info.c_str()) != 0)
    lv_label_set_text(this->w_.settings_info, info.c_str());
  if (strcmp(lv_label_get_text(this->w_.firmware_label), button) != 0)
    lv_label_set_text(this->w_.firmware_label, button);
  // The list shows which network is in use, so fill it again when that changes, unless a dialog is over it
  if (wifi != this->wifi_shown_ && lv_obj_has_flag(this->w_.wifi_dialog, LV_OBJ_FLAG_HIDDEN)) {
    this->wifi_shown_ = wifi;
    this->fill_wifi_list_();
  }
}

bool TugUi::firmware_button() {
  switch (this->logger_->firmware_state()) {
    case FirmwareState::FIRMWARE_STATE_CHECKING:
      return false;
    case FirmwareState::FIRMWARE_STATE_AVAILABLE:
      if (!this->logger_->is_flying())
        return true;
      lv_label_set_text(this->w_.settings_info, "Not while flying");
      return false;
    default:
      this->logger_->request_firmware_check();
      this->refresh_settings_();
      return false;
  }
}

void TugUi::firmware_install_failed() {
  this->logger_->firmware_install_failed();
  this->refresh_settings_();
}

// Over the pages on the ground, until it is tapped; never in flight, nor over the settings, which say it anyway
void TugUi::refresh_update_notice_() {
  if (this->w_.update_notice == nullptr)
    return;
  const UpdateNotice notice = this->logger_->update_notice();
  const bool show = notice.available && notice != this->notice_seen_ && !this->splash_active_ &&
                    !this->logger_->is_flying() && lv_screen_active() != this->w_.settings_page->obj;
  if (show) {
    std::string text = "New firmware";
    if (notice.built != 0) {
      text += ", built " + local_time_text(notice.built);
    } else if (notice.uploaded != 0) {
      text += ", uploaded " + local_time_text(notice.uploaded);
    }
    text += "\nConnect to Wi-Fi with internet and install it in Settings";
    if (strcmp(lv_label_get_text(this->w_.update_notice_label), text.c_str()) != 0)
      lv_label_set_text(this->w_.update_notice_label, text.c_str());
  }
  set_hidden(this->w_.update_notice, !show);
}

void TugUi::open_update_notice() {
  this->notice_seen_ = this->logger_->update_notice();
  this->show_settings();
  this->refresh_update_notice_();
}

void TugUi::show_settings() {
  lv_label_set_text(this->w_.settings_info, "");
  this->refresh_settings_();
  this->wifi_dialog_close();
  this->show_wifi_list();
  this->show_(this->w_.settings_page);
}

void TugUi::show_wifi_list() {
#ifdef USE_TUG_LOGGER_WIFI_NETWORKS
  auto *networks = this->logger_->get_wifi_networks();
  if (networks == nullptr)
    return;
  networks->request_scan();
  this->wifi_delete_armed_.clear();
  this->fill_wifi_list_();
#endif
}

#ifdef USE_TUG_LOGGER_WIFI_NETWORKS
// The signal as one to four bars
static const char *signal_icon(int8_t rssi) {
  return rssi >= -55 ? ICON_SIGNAL_4 : rssi >= -67 ? ICON_SIGNAL_3 : rssi >= -75 ? ICON_SIGNAL_2 : ICON_SIGNAL_1;
}

// The network in use; known and in range; in range and not known; known and out of range
static uint8_t wifi_rank(const wifi_networks::NetworkInfo &info) {
  if (info.connected)
    return 0;
  if (info.visible)
    return info.known ? 1 : 2;
  return 3;
}
#endif

void TugUi::fill_wifi_list_() {
#ifdef USE_TUG_LOGGER_WIFI_NETWORKS
  auto *networks = this->logger_->get_wifi_networks();
  if (networks == nullptr)
    return;
  lv_obj_clean(this->w_.wifi_list);
  static wifi_networks::NetworkInfo list[wifi_networks::MAX_LISTED];
  const size_t count = networks->get_networks(list, wifi_networks::MAX_LISTED);
  // In range, the strongest first
  std::stable_sort(list, list + count, [](const wifi_networks::NetworkInfo &a, const wifi_networks::NetworkInfo &b) {
    const uint8_t rank_a = wifi_rank(a), rank_b = wifi_rank(b);
    return rank_a != rank_b ? rank_a < rank_b : a.rssi > b.rssi;
  });
  for (size_t i = 0; i != count; i++) {
    const auto &info = list[i];
    const std::string ssid = info.ssid;
    const bool known = info.known, secured = info.secured, saved = info.saved;
    // An open SkyEcho can't be joined with a password, so don't offer to set one
    const bool can_set_password = secured || !info.skyecho;
    std::string text = std::string(info.visible ? signal_icon(info.rssi) : ICON_NOT_IN_RANGE) + " " + ssid;
    if (secured)
      text += std::string(" ") + ICON_LOCK;
    if (info.connected)
      text += "  In use";
    if (info.skyecho) {
      text += "  SkyEcho";
    } else if (saved) {
      text += "  Saved";
    }
    this->add_row_(this->w_.wifi_list, text, [this, networks, ssid, known, secured, saved, can_set_password]() {
      this->wifi_ssid_ = ssid;
      if (known) {
        this->open_wifi_dialog_(saved, can_set_password);
      } else if (secured) {
        this->open_picker_(PickerMode::PICKER_MODE_WIFI_PASSWORD, TowField::TOW_FIELD_GLIDER);
      } else {
        networks->connect(ssid.c_str(), "");
        networks->set_automatic();
      }
    });
    // A club network, marked at the row's end; it has no delete button, as the next list from the Worker would bring it
    // back
    if (known && !saved && !info.skyecho) {
      lv_obj_t *row = lv_obj_get_child(this->w_.wifi_list, -1);
      lv_obj_set_style_pad_right(row, this->w_.row_height, LV_PART_MAIN);
      lv_obj_t *icon = lv_label_create(row);
      lv_label_set_text(icon, ICON_CLUB);
      lv_obj_add_flag(icon, LV_OBJ_FLAG_IGNORE_LAYOUT);
      lv_obj_align(icon, LV_ALIGN_RIGHT_MID, this->w_.row_height - 8, 0);
    }
    // Only a network saved here can be forgotten
    if (saved) {
      this->add_delete_button_(this->w_.wifi_list, this->wifi_delete_armed_ == ssid, [this, networks, ssid]() {
        if (this->wifi_delete_armed_ != ssid) {
          this->wifi_delete_armed_ = ssid;
        } else {
          this->wifi_delete_armed_.clear();
          networks->forget(ssid.c_str());
        }
        // Not from inside this button's own event: the list it is in is rebuilt
        lv_async_call([](void *ui) { static_cast<TugUi *>(ui)->fill_wifi_list_(); }, this);
      });
    }
  }
#endif
}

void TugUi::open_wifi_dialog_(bool saved, bool can_set_password) {
  lv_label_set_text(this->w_.wifi_dialog_title, this->wifi_ssid_.c_str());
  // A network from the configuration has nothing saved to forget
  set_hidden(this->w_.wifi_forget_button, !saved);
  set_hidden(this->w_.wifi_password_button, !can_set_password);
  set_hidden(this->w_.wifi_dialog, false);
}

void TugUi::wifi_dialog_close() { set_hidden(this->w_.wifi_dialog, true); }

void TugUi::wifi_connect() {
  this->wifi_dialog_close();
#ifdef USE_TUG_LOGGER_WIFI_NETWORKS
  if (auto *networks = this->logger_->get_wifi_networks(); networks != nullptr) {
    // A known network: joined with its own password
    networks->connect(this->wifi_ssid_.c_str(), nullptr);
    this->wifi_list_refresh_ticks_ = WIFI_LIST_REFRESH_TICKS;
  }
#endif
}

void TugUi::wifi_change_password() {
  this->wifi_dialog_close();
  this->open_picker_(PickerMode::PICKER_MODE_WIFI_PASSWORD, TowField::TOW_FIELD_GLIDER);
}

void TugUi::wifi_forget() {
  this->wifi_dialog_close();
#ifdef USE_TUG_LOGGER_WIFI_NETWORKS
  if (auto *networks = this->logger_->get_wifi_networks(); networks != nullptr) {
    networks->forget(this->wifi_ssid_.c_str());
    this->wifi_list_refresh_ticks_ = WIFI_LIST_REFRESH_TICKS;
  }
#endif
}

}  // namespace esphome::tug_logger

#endif
