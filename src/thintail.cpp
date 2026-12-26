#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include <fcntl.h>
#include <linux/netlink.h>
#include <sys/socket.h>
#include <unistd.h>

#include <gio/gio.h>
#include <glib-unix.h>
#include <glib.h>
#include <keybinder.h>
#include <pulse/glib-mainloop.h>
#include <pulse/pulseaudio.h>

#include <NetworkManager.h>
#include <libxfce4panel/libxfce4panel.h>

namespace {

constexpr int kPopupMargin = 12;
constexpr int kVolumeStep = 5;
constexpr int kMinBrightness = 5;

struct SinkEntry {
    uint32_t index = PA_INVALID_INDEX;
    std::string name;
    std::string description;
};

struct SinkAction;

struct ThinTail;

struct SinkAction {
    ThinTail *self = nullptr;
    uint32_t index = PA_INVALID_INDEX;
};

struct AsyncRequest {
    ThinTail *self = nullptr;
};

struct BacklightInfo {
    std::string name;
    int max_brightness = 0;
    int brightness = 0;
    int priority = 3;
};

enum class NmAsyncKind { Client, Scan, ActivateNew, Deactivate, Delete, SetWireless };

struct NmAsync {
    ThinTail *self = nullptr;
    NmAsyncKind kind = NmAsyncKind::Client;
    GObject *object = nullptr;
    GObject *extra = nullptr;
    std::string ssid;
    std::string uuid;
    bool password_attempted = false;
};

struct WifiNetwork {
    std::string ssid;
    std::string display;
    std::string ap_path;
    std::string device_path;
    uint8_t strength = 0;
    bool secure = false;
    bool wep = false;
    bool sae_only = false;
    bool connected = false;
    bool saved = false;
    std::string connection_uuid;
};

struct WifiPending {
    bool active = false;
    std::string ssid;
    bool password_attempted = false;
    std::string created_uuid;
    NMActiveConnection *active_conn = nullptr;
    gulong active_handler = 0;
};

struct WifiAction {
    ThinTail *self = nullptr;
    std::string ssid;
};

struct ThinTail {
    XfcePanelPlugin *plugin = nullptr;
    GtkWidget *button = nullptr;
    GtkWidget *panel_box = nullptr;
    GtkWidget *wifi_panel_icon = nullptr;
    GtkWidget *mic_panel_icon = nullptr;
    GtkWidget *volume_panel_icon = nullptr;
    GtkWidget *battery_panel_icon = nullptr;
    GtkWidget *battery_panel_label = nullptr;
    GtkWidget *popup = nullptr;
    GtkWidget *popup_box = nullptr;
    GtkWidget *properties_dialog = nullptr;
    bool grabbed = false;
    bool show_battery_percentage = true;
    bool classic_style = true;

    GtkWidget *mute_button = nullptr;
    GtkWidget *mute_image = nullptr;
    GtkWidget *volume_slider = nullptr;
    GtkWidget *device_button = nullptr;
    GtkWidget *device_menu = nullptr;

    GDBusConnection *session_bus = nullptr;
    AsyncRequest *session_bus_request = nullptr;
    AsyncRequest *notify_request = nullptr;
    bool notify_in_flight = false;
    bool notify_pending = false;
    uint32_t notification_id = 0;

    pa_glib_mainloop *pa_mainloop = nullptr;
    pa_context *context = nullptr;
    pa_operation *subscribe_op = nullptr;
    pa_operation *server_op = nullptr;
    pa_operation *default_sink_op = nullptr;
    pa_operation *sink_list_op = nullptr;
    pa_operation *source_list_op = nullptr;
    bool mic_active = false;
    bool enumerated_mic_active = false;
    guint reconnect_id = 0;
    guint reconnect_delay = 1;

    bool audio_ready = false;
    bool syncing = false;

    uint32_t sink_index = PA_INVALID_INDEX;
    uint8_t sink_channels = 0;
    pa_cvolume sink_volume{};
    bool sink_muted = false;
    int volume_percent = 0;
    std::string default_sink_name;
    std::vector<SinkEntry> sinks;
    std::vector<SinkEntry> enumerated_sinks;

    GtkWidget *battery_button = nullptr;
    GtkWidget *battery_icon = nullptr;
    GtkWidget *battery_button_label = nullptr;
    bool battery_present = false;
    int battery_percent = 0;
    std::string network_tooltip;

    GtkWidget *brightness_row = nullptr;
    GtkWidget *brightness_slider = nullptr;
    bool has_backlight = false;
    std::string backlight_name;
    int backlight_max = 0;
    int uevent_fd = -1;
    guint uevent_watch_id = 0;
    int brightness_percent = 100;
    bool brightness_syncing = false;

    GDBusConnection *system_bus = nullptr;
    AsyncRequest *bus_request = nullptr;
    GDBusProxy *battery_proxy = nullptr;
    gulong battery_changed_id = 0;
    AsyncRequest *battery_request = nullptr;

    GtkWidget *wifi_section = nullptr;
    GtkWidget *wifi_linked = nullptr;
    GtkWidget *wifi_button = nullptr;
    GtkWidget *wifi_arrow = nullptr;
    GtkWidget *wired_row = nullptr;
    GtkWidget *wired_label = nullptr;
    GtkWidget *wifi_list_scroll = nullptr;
    GtkWidget *wifi_list = nullptr;
    GtkWidget *password_box = nullptr;
    GtkWidget *password_label = nullptr;
    GtkWidget *password_entry = nullptr;
    GtkWidget *password_button = nullptr;
    GtkWidget *password_error_label = nullptr;
    GtkWidget *wifi_error_label = nullptr;
    bool wifi_syncing = false;
    bool wifi_list_expanded = false;
    bool password_prompt = false;
    std::string password_ssid;
    std::string password_error;
    std::string wifi_error;
    NMClient *nm_client = nullptr;
    AsyncRequest *nm_request = nullptr;
    std::vector<NmAsync *> nm_async;
    std::vector<WifiNetwork> wifi_networks;
    WifiPending wifi_pending;
};

void hide_popup(ThinTail *self);
void update_wifi_ui(ThinTail *self);
void position_popup(ThinTail *self);
void request_wifi_scan(ThinTail *self);
void cleanup_wifi(ThinTail *self);
void connect_wifi(ThinTail *self);

gboolean on_popup_key_press(GtkWidget *, GdkEventKey *event, gpointer user_data)
{
    auto *self = static_cast<ThinTail *>(user_data);
    if (event->keyval == GDK_KEY_Escape) {
        hide_popup(self);
        return TRUE;
    }
    return FALSE;
}

gboolean on_popup_button_press(GtkWidget *widget, GdkEventButton *event, gpointer user_data)
{
    auto *self = static_cast<ThinTail *>(user_data);
    if (event->type != GDK_BUTTON_PRESS)
        return FALSE;

    GdkWindow *window = gtk_widget_get_window(widget);
    if (window == nullptr)
        return FALSE;

    int origin_x = 0;
    int origin_y = 0;
    gdk_window_get_origin(window, &origin_x, &origin_y);
    const int width = gdk_window_get_width(window);
    const int height = gdk_window_get_height(window);

    if (event->x_root < origin_x || event->y_root < origin_y
        || event->x_root >= origin_x + width || event->y_root >= origin_y + height) {
        hide_popup(self);
        return TRUE;
    }
    return FALSE;
}

gboolean grab_input(ThinTail *self)
{
    GdkWindow *window = gtk_widget_get_window(self->popup);
    if (window == nullptr || !gdk_window_is_viewable(window))
        return FALSE;

    GdkSeat *seat = gdk_display_get_default_seat(gdk_window_get_display(window));
    if (seat == nullptr)
        return FALSE;

    GdkEvent *event = gtk_get_current_event();
    const GdkGrabStatus status = gdk_seat_grab(
        seat, window,
        static_cast<GdkSeatCapabilities>(GDK_SEAT_CAPABILITY_POINTER | GDK_SEAT_CAPABILITY_KEYBOARD),
        TRUE, nullptr, event, nullptr, nullptr);
    if (event != nullptr)
        gdk_event_free(event);

    self->grabbed = status == GDK_GRAB_SUCCESS;
    return self->grabbed;
}

gboolean on_popup_map_event(GtkWidget *, GdkEvent *, gpointer user_data)
{
    auto *self = static_cast<ThinTail *>(user_data);
    if (!self->grabbed)
        grab_input(self);
    return FALSE;
}

void release_grab(ThinTail *self)
{
    if (!self->grabbed)
        return;

    GdkWindow *window = gtk_widget_get_window(self->popup);
    if (window != nullptr) {
        GdkSeat *seat = gdk_display_get_default_seat(gdk_window_get_display(window));
        if (seat != nullptr)
            gdk_seat_ungrab(seat);
    }
    self->grabbed = false;
}

void hide_popup(ThinTail *self)
{
    if (!gtk_widget_get_visible(self->popup))
        return;

    release_grab(self);
    xfce_panel_plugin_block_autohide(self->plugin, FALSE);
    gtk_widget_hide(self->popup);
}

void show_popup(ThinTail *self)
{
    if (gtk_widget_get_visible(self->popup)) {
        hide_popup(self);
        return;
    }

    self->wifi_list_expanded = false;
    update_wifi_ui(self);
    request_wifi_scan(self);
    gtk_widget_show_all(self->popup);
    position_popup(self);

    GdkWindow *popup_window = gtk_widget_get_window(self->popup);
    if (popup_window != nullptr)
        gdk_window_focus(popup_window, GDK_CURRENT_TIME);
    if (!self->grabbed)
        grab_input(self);
    xfce_panel_plugin_block_autohide(self->plugin, TRUE);
}

void position_popup(ThinTail *self)
{
    if (self->popup == nullptr || !gtk_widget_get_visible(self->popup))
        return;

    GdkRectangle area = {0, 0, 1, 1};
    GdkDisplay *display = gdk_display_get_default();
    if (display != nullptr) {
        GdkWindow *button_window = gtk_widget_get_window(self->button);
        GdkMonitor *monitor = button_window != nullptr
            ? gdk_display_get_monitor_at_window(display, button_window)
            : gdk_display_get_primary_monitor(display);
        if (monitor == nullptr)
            monitor = gdk_display_get_monitor(display, 0);
        if (monitor != nullptr)
            gdk_monitor_get_workarea(monitor, &area);
    }

    int width = 0;
    int height = 0;
    GtkWidget *content = gtk_bin_get_child(GTK_BIN(self->popup));
    if (content != nullptr) {
        GtkRequisition size;
        gtk_widget_get_preferred_size(content, nullptr, &size);
        width = size.width;
        height = size.height;
    }
    if (width <= 0 || height <= 0)
        gtk_window_get_size(GTK_WINDOW(self->popup), &width, &height);
    if (width <= 0 || height <= 0)
        return;

    const int margin = self->classic_style ? 0 : kPopupMargin;
    const int x = std::max(area.x, area.x + area.width - width - margin);
    const int y = std::max(area.y, area.y + area.height - height - margin);
    gtk_window_move(GTK_WINDOW(self->popup), x, y);
}

void on_button_clicked(GtkButton *, gpointer user_data)
{
    show_popup(static_cast<ThinTail *>(user_data));
}

gint panel_icon_size(XfcePanelPlugin *plugin)
{
    const gint size = xfce_panel_plugin_get_icon_size(plugin);
    return size > 0 ? size : 22;
}

gboolean on_size_changed(XfcePanelPlugin *plugin, gint, gpointer user_data)
{
    auto *self = static_cast<ThinTail *>(user_data);
    const gint size = panel_icon_size(plugin);
    if (self->wifi_panel_icon != nullptr)
        gtk_image_set_pixel_size(GTK_IMAGE(self->wifi_panel_icon), size);
    if (self->mic_panel_icon != nullptr)
        gtk_image_set_pixel_size(GTK_IMAGE(self->mic_panel_icon), size);
    if (self->volume_panel_icon != nullptr)
        gtk_image_set_pixel_size(GTK_IMAGE(self->volume_panel_icon), size);
    if (self->battery_panel_icon != nullptr)
        gtk_image_set_pixel_size(GTK_IMAGE(self->battery_panel_icon), size);
    return TRUE;
}

void cancel_operation(pa_operation *&op)
{
    if (op == nullptr)
        return;
    pa_operation_cancel(op);
    pa_operation_unref(op);
    op = nullptr;
}

pa_volume_t volume_for_percent(int percent)
{
    const int clamped = std::clamp(percent, 0, 100);
    return static_cast<pa_volume_t>(
        static_cast<uint64_t>(clamped) * PA_VOLUME_NORM / 100);
}

int percent_for_volume(pa_volume_t volume)
{
    const uint64_t value = static_cast<uint64_t>(volume) * 100 + PA_VOLUME_NORM / 2;
    return static_cast<int>(std::min<uint64_t>(100, value / PA_VOLUME_NORM));
}

const char *volume_icon(bool muted, int percent)
{
    if (muted || percent == 0)
        return "audio-volume-muted-symbolic";
    if (percent <= 33)
        return "audio-volume-low-symbolic";
    if (percent <= 66)
        return "audio-volume-medium-symbolic";
    return "audio-volume-high-symbolic";
}

void update_mute_icon(ThinTail *self, bool muted, int percent)
{
    const char *icon = volume_icon(muted, percent);
    if (self->mute_image != nullptr)
        gtk_image_set_from_icon_name(GTK_IMAGE(self->mute_image), icon, GTK_ICON_SIZE_BUTTON);
    const bool has_sink = self->audio_ready && self->sink_index != PA_INVALID_INDEX;
    if (self->volume_panel_icon != nullptr) {
        gtk_image_set_from_icon_name(GTK_IMAGE(self->volume_panel_icon),
                                     has_sink ? icon : "audio-volume-muted-symbolic",
                                     GTK_ICON_SIZE_BUTTON);
    }
}

void update_volume_controls(ThinTail *self)
{
    const bool has_sink = self->audio_ready && self->sink_index != PA_INVALID_INDEX;
    gtk_widget_set_sensitive(self->volume_slider, has_sink);
    gtk_widget_set_sensitive(self->mute_button, has_sink);
    gtk_widget_set_sensitive(self->device_button, has_sink);
}

void set_slider_tooltip(GtkWidget *slider, const char *name, int percent, bool show)
{
    if (slider == nullptr)
        return;
    gchar *text = g_strdup_printf("%s: %d%%", name, percent);
    gtk_widget_set_tooltip_text(slider, text);
    g_free(text);
    if (show)
        gtk_widget_trigger_tooltip_query(slider);
}

void update_panel_tooltip(ThinTail *self)
{
    if (self->button == nullptr)
        return;
    std::vector<std::string> lines;
    if (self->audio_ready && self->sink_index != PA_INVALID_INDEX) {
        lines.push_back("Volume: " + std::to_string(self->volume_percent) + "%"
                        + (self->sink_muted ? " (muted)" : ""));
    }
    if (self->mic_active)
        lines.push_back("Microphone: active");
    if (self->battery_present)
        lines.push_back("Battery: " + std::to_string(self->battery_percent) + "%");
    if (!self->network_tooltip.empty())
        lines.push_back(self->network_tooltip);

    std::string text;
    for (const std::string &line : lines) {
        if (!text.empty())
            text += "\n";
        text += line;
    }
    gtk_widget_set_tooltip_text(self->button,
                                text.empty() ? "ThinTail" : text.c_str());
}

void update_volume_widgets(ThinTail *self, int percent, bool muted)
{
    self->syncing = true;
    gtk_range_set_value(GTK_RANGE(self->volume_slider), percent);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->mute_button), muted);
    update_mute_icon(self, muted, percent);
    set_slider_tooltip(self->volume_slider, "Volume", percent, false);
    self->syncing = false;
    update_panel_tooltip(self);
}

void on_source_list_entry(pa_context *context, const pa_source_info *info,
                          int eol, void *user_data)
{
    auto *self = static_cast<ThinTail *>(user_data);
    if (self->context != context)
        return;

    if (eol != 0) {
        self->mic_active = self->enumerated_mic_active;
        if (self->mic_panel_icon != nullptr)
            gtk_widget_set_visible(self->mic_panel_icon, self->mic_active);
        update_panel_tooltip(self);
        return;
    }
    if (info == nullptr)
        return;
    if (info->monitor_of_sink == PA_INVALID_INDEX
        && info->state == PA_SOURCE_RUNNING)
        self->enumerated_mic_active = true;
}

void request_source_list(ThinTail *self)
{
    if (self->context == nullptr || !self->audio_ready)
        return;
    cancel_operation(self->source_list_op);
    self->enumerated_mic_active = false;
    self->source_list_op = pa_context_get_source_info_list(
        self->context, on_source_list_entry, self);
}

void sink_action_free(gpointer data)
{
    delete static_cast<SinkAction *>(data);
}

void on_device_item_toggled(GtkCheckMenuItem *item, gpointer user_data)
{
    auto *action = static_cast<SinkAction *>(user_data);
    ThinTail *self = action->self;
    if (self == nullptr || self->syncing
        || !gtk_check_menu_item_get_active(item))
        return;
    if (!self->audio_ready || self->context == nullptr)
        return;
    for (const SinkEntry &sink : self->sinks) {
        if (sink.index == action->index) {
            pa_operation *op = pa_context_set_default_sink(
                self->context, sink.name.c_str(), nullptr, nullptr);
            if (op != nullptr)
                pa_operation_unref(op);
            break;
        }
    }
}

void rebuild_device_menu(ThinTail *self)
{
    if (self->device_menu == nullptr)
        return;
    const bool was_syncing = self->syncing;
    self->syncing = true;
    GList *children = gtk_container_get_children(GTK_CONTAINER(self->device_menu));
    for (GList *item = children; item != nullptr; item = item->next)
        gtk_widget_destroy(GTK_WIDGET(item->data));
    g_list_free(children);

    uint32_t selected_index = self->sink_index;
    if (selected_index == PA_INVALID_INDEX && !self->default_sink_name.empty()) {
        for (const SinkEntry &sink : self->sinks) {
            if (sink.name == self->default_sink_name) {
                selected_index = sink.index;
                break;
            }
        }
    }
    for (const SinkEntry &sink : self->sinks) {
        const std::string &label = sink.description.empty()
            ? sink.name
            : sink.description;
        GtkWidget *item = gtk_check_menu_item_new_with_label(label.c_str());
        gtk_check_menu_item_set_draw_as_radio(GTK_CHECK_MENU_ITEM(item), TRUE);
        gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(item),
                                       sink.index == selected_index);
        auto *action = new SinkAction{self, sink.index};
        g_object_set_data_full(G_OBJECT(item), "sink-action", action, sink_action_free);
        g_signal_connect(item, "toggled", G_CALLBACK(on_device_item_toggled), action);
        gtk_menu_shell_append(GTK_MENU_SHELL(self->device_menu), item);
        gtk_widget_show(item);
    }
    gtk_widget_set_visible(self->device_button, self->sinks.size() > 1);
    self->syncing = was_syncing;
}

void request_sink_list(ThinTail *self);

void request_server_info(ThinTail *self);

void request_default_sink_info(ThinTail *self);

void on_default_sink_info(pa_context *context, const pa_sink_info *info,
                          int eol, void *user_data)
{
    auto *self = static_cast<ThinTail *>(user_data);
    if (self->context != context || eol != 0 || info == nullptr)
        return;

    self->sink_index = info->index;
    const int channels = info->volume.channels > 0
        ? info->volume.channels
        : info->channel_map.channels;
    self->sink_channels = static_cast<uint8_t>(std::clamp(channels, 1, static_cast<int>(PA_CHANNELS_MAX)));
    self->sink_volume = info->volume;
    self->sink_muted = info->mute;
    self->volume_percent = percent_for_volume(pa_cvolume_avg(&info->volume));
    update_volume_widgets(self, self->volume_percent, self->sink_muted);
    rebuild_device_menu(self);
    update_volume_controls(self);
}

void request_default_sink_info(ThinTail *self)
{
    if (self->context == nullptr || !self->audio_ready)
        return;
    cancel_operation(self->default_sink_op);
    const char *name = self->default_sink_name.empty()
        ? nullptr
        : self->default_sink_name.c_str();
    self->default_sink_op = pa_context_get_sink_info_by_name(
        self->context, name, on_default_sink_info, self);
}

void on_server_info(pa_context *context, const pa_server_info *info, void *user_data)
{
    auto *self = static_cast<ThinTail *>(user_data);
    if (self->context != context || info == nullptr)
        return;
    self->default_sink_name = info->default_sink_name != nullptr
        ? info->default_sink_name
        : "";
    request_default_sink_info(self);
}

void request_server_info(ThinTail *self)
{
    if (self->context == nullptr || !self->audio_ready)
        return;
    cancel_operation(self->server_op);
    self->server_op = pa_context_get_server_info(self->context, on_server_info, self);
}

void on_sink_list_entry(pa_context *context, const pa_sink_info *info,
                        int eol, void *user_data)
{
    auto *self = static_cast<ThinTail *>(user_data);
    if (self->context != context)
        return;

    if (eol != 0) {
        self->sinks = self->enumerated_sinks;
        self->enumerated_sinks.clear();
        rebuild_device_menu(self);
        update_volume_controls(self);
        return;
    }
    if (info == nullptr)
        return;

    SinkEntry sink;
    sink.index = info->index;
    sink.name = info->name != nullptr ? info->name : "";
    sink.description = info->description != nullptr ? info->description : "";
    self->enumerated_sinks.push_back(std::move(sink));
}

void request_sink_list(ThinTail *self)
{
    if (self->context == nullptr || !self->audio_ready)
        return;
    cancel_operation(self->sink_list_op);
    self->enumerated_sinks.clear();
    self->sink_list_op = pa_context_get_sink_info_list(
        self->context, on_sink_list_entry, self);
}

void mark_audio_unavailable(ThinTail *self)
{
    self->audio_ready = false;
    self->sink_index = PA_INVALID_INDEX;
    self->sink_channels = 0;
    self->sink_muted = false;
    self->volume_percent = 0;
    self->mic_active = false;
    self->enumerated_mic_active = false;
    if (self->mic_panel_icon != nullptr)
        gtk_widget_set_visible(self->mic_panel_icon, FALSE);
    self->default_sink_name.clear();
    self->sinks.clear();
    self->enumerated_sinks.clear();
    rebuild_device_menu(self);
    update_volume_widgets(self, 0, false);
    update_volume_controls(self);
}

gboolean reconnect_audio(gpointer user_data);

void schedule_reconnect(ThinTail *self)
{
    if (self->reconnect_id != 0)
        return;
    self->reconnect_id = g_timeout_add_seconds(self->reconnect_delay, reconnect_audio, self);
    self->reconnect_delay = std::min<guint>(self->reconnect_delay * 2, 2);
}

void on_subscribed(pa_context *context, int success, void *user_data)
{
    auto *self = static_cast<ThinTail *>(user_data);
    if (self->context != context)
        return;
    if (success == 0) {
        mark_audio_unavailable(self);
        schedule_reconnect(self);
        return;
    }
    request_server_info(self);
    request_sink_list(self);
    request_source_list(self);
}

void on_pa_event(pa_context *context, pa_subscription_event_type_t type,
                 uint32_t index, void *user_data)
{
    auto *self = static_cast<ThinTail *>(user_data);
    if (self->context != context)
        return;

    const auto facility = static_cast<pa_subscription_event_type_t>(
        type & PA_SUBSCRIPTION_EVENT_FACILITY_MASK);
    const auto event_type = static_cast<pa_subscription_event_type_t>(
        type & PA_SUBSCRIPTION_EVENT_TYPE_MASK);

    if (facility == PA_SUBSCRIPTION_EVENT_SERVER) {
        request_server_info(self);
    } else if (facility == PA_SUBSCRIPTION_EVENT_SINK) {
        request_sink_list(self);
        if (event_type == PA_SUBSCRIPTION_EVENT_REMOVE) {
            request_server_info(self);
        } else if (index == self->sink_index
                   || event_type == PA_SUBSCRIPTION_EVENT_NEW) {
            request_default_sink_info(self);
        }
    } else if (facility == PA_SUBSCRIPTION_EVENT_SOURCE) {
        request_source_list(self);
    }
}

void on_pa_state(pa_context *context, void *user_data)
{
    auto *self = static_cast<ThinTail *>(user_data);
    if (self->context != context)
        return;

    switch (pa_context_get_state(context)) {
    case PA_CONTEXT_READY:
        self->audio_ready = true;
        self->reconnect_delay = 1;
        cancel_operation(self->subscribe_op);
        self->subscribe_op = pa_context_subscribe(
            context,
            static_cast<pa_subscription_mask_t>(
                PA_SUBSCRIPTION_MASK_SERVER | PA_SUBSCRIPTION_MASK_SINK
                    | PA_SUBSCRIPTION_MASK_SOURCE),
            on_subscribed, self);
        if (self->subscribe_op == nullptr) {
            mark_audio_unavailable(self);
            schedule_reconnect(self);
        }
        break;
    case PA_CONTEXT_FAILED:
    case PA_CONTEXT_TERMINATED:
        mark_audio_unavailable(self);
        schedule_reconnect(self);
        break;
    default:
        break;
    }
}

void teardown_audio(ThinTail *self)
{
    cancel_operation(self->subscribe_op);
    cancel_operation(self->server_op);
    cancel_operation(self->default_sink_op);
    cancel_operation(self->sink_list_op);
    cancel_operation(self->source_list_op);
    if (self->context != nullptr) {
        pa_context_set_state_callback(self->context, nullptr, nullptr);
        pa_context_disconnect(self->context);
        pa_context_unref(self->context);
        self->context = nullptr;
    }
    if (self->pa_mainloop != nullptr) {
        pa_glib_mainloop_free(self->pa_mainloop);
        self->pa_mainloop = nullptr;
    }
    self->audio_ready = false;
}

void connect_audio(ThinTail *self)
{
    if (self->pa_mainloop == nullptr)
        self->pa_mainloop = pa_glib_mainloop_new(g_main_context_default());
    if (self->pa_mainloop == nullptr) {
        mark_audio_unavailable(self);
        schedule_reconnect(self);
        return;
    }

    pa_mainloop_api *api = pa_glib_mainloop_get_api(self->pa_mainloop);
    self->context = pa_context_new(api, "ThinTail");
    if (self->context == nullptr) {
        mark_audio_unavailable(self);
        schedule_reconnect(self);
        return;
    }

    pa_context_set_state_callback(self->context, on_pa_state, self);
    pa_context_set_subscribe_callback(self->context, on_pa_event, self);

    if (pa_context_connect(self->context, nullptr, PA_CONTEXT_NOAUTOSPAWN, nullptr) < 0) {
        teardown_audio(self);
        mark_audio_unavailable(self);
        schedule_reconnect(self);
    }
}

gboolean reconnect_audio(gpointer user_data)
{
    auto *self = static_cast<ThinTail *>(user_data);
    self->reconnect_id = 0;
    teardown_audio(self);
    connect_audio(self);
    return G_SOURCE_REMOVE;
}

void apply_volume(ThinTail *self, int percent)
{
    if (!self->audio_ready || self->context == nullptr
        || self->sink_index == PA_INVALID_INDEX || self->sink_channels == 0)
        return;

    pa_cvolume volume = self->sink_volume;
    pa_cvolume_set(&volume, self->sink_channels, volume_for_percent(percent));
    pa_operation *op = pa_context_set_sink_volume_by_index(
        self->context, self->sink_index, &volume, nullptr, nullptr);
    if (op != nullptr)
        pa_operation_unref(op);
}

void on_volume_changed(GtkRange *range, gpointer user_data)
{
    auto *self = static_cast<ThinTail *>(user_data);
    const int percent = std::clamp(
        static_cast<int>(gtk_range_get_value(range) + 0.5), 0, 100);
    self->volume_percent = percent;
    update_mute_icon(self, self->sink_muted, percent);
    set_slider_tooltip(self->volume_slider, "Volume", percent, !self->syncing);

    if (self->syncing)
        return;
    apply_volume(self, percent);
}

void on_mute_toggled(GtkToggleButton *button, gpointer user_data)
{
    auto *self = static_cast<ThinTail *>(user_data);
    const bool muted = gtk_toggle_button_get_active(button);
    update_mute_icon(self, muted, self->volume_percent);
    if (self->syncing)
        return;

    self->sink_muted = muted;
    update_panel_tooltip(self);
    if (!self->audio_ready || self->context == nullptr
        || self->sink_index == PA_INVALID_INDEX)
        return;
    pa_operation *op = pa_context_set_sink_mute_by_index(
        self->context, self->sink_index, muted ? 1 : 0, nullptr, nullptr);
    if (op != nullptr)
        pa_operation_unref(op);
}

gboolean on_button_scroll(GtkWidget *, GdkEventScroll *event, gpointer user_data)
{
    auto *self = static_cast<ThinTail *>(user_data);
    if (!self->audio_ready || self->context == nullptr
        || self->sink_index == PA_INVALID_INDEX)
        return FALSE;

    int direction = 0;
    if (event->direction == GDK_SCROLL_UP) {
        direction = 1;
    } else if (event->direction == GDK_SCROLL_DOWN) {
        direction = -1;
    } else if (event->direction == GDK_SCROLL_SMOOTH) {
        gdouble delta_x = 0;
        gdouble delta_y = 0;
        if (gdk_event_get_scroll_deltas(reinterpret_cast<GdkEvent *>(event),
                                        &delta_x, &delta_y)) {
            if (delta_y < 0)
                direction = 1;
            else if (delta_y > 0)
                direction = -1;
        }
    }
    if (direction == 0)
        return FALSE;

    const int percent = std::clamp(
        self->volume_percent + direction * kVolumeStep, 0, 100);
    if (percent == self->volume_percent)
        return TRUE;

    self->volume_percent = percent;
    update_volume_widgets(self, percent, self->sink_muted);
    apply_volume(self, percent);
    return TRUE;
}

void send_volume_notification(ThinTail *self);

void on_notify_done(GObject *source, GAsyncResult *result, gpointer user_data)
{
    auto *request = static_cast<AsyncRequest *>(user_data);
    ThinTail *self = request->self;
    if (self != nullptr && self->notify_request == request)
        self->notify_request = nullptr;
    delete request;

    GError *error = nullptr;
    GVariant *reply = g_dbus_connection_call_finish(
        G_DBUS_CONNECTION(source), result, &error);
    if (error != nullptr)
        g_error_free(error);
    if (reply != nullptr) {
        guint32 id = 0;
        g_variant_get(reply, "(u)", &id);
        if (self != nullptr)
            self->notification_id = id;
        g_variant_unref(reply);
    }
    if (self == nullptr)
        return;

    self->notify_in_flight = false;
    if (self->notify_pending) {
        self->notify_pending = false;
        send_volume_notification(self);
    }
}

void send_volume_notification(ThinTail *self)
{
    if (self->session_bus == nullptr) {
        self->notify_pending = true;
        return;
    }
    if (self->notify_in_flight) {
        self->notify_pending = true;
        return;
    }

    const std::string summary = "Volume " + std::to_string(self->volume_percent) + "%";
    const char *body = self->sink_muted ? "Muted" : "";
    GVariant *params = g_variant_new(
        "(susss@as@a{sv}i)",
        "ThinTail",
        static_cast<guint32>(self->notification_id),
        volume_icon(self->sink_muted, self->volume_percent),
        summary.c_str(),
        body,
        g_variant_new_array(G_VARIANT_TYPE_STRING, nullptr, 0),
        g_variant_new_array(G_VARIANT_TYPE("{sv}"), nullptr, 0),
        2000);
    self->notify_in_flight = true;
    self->notify_request = new AsyncRequest{self};
    g_dbus_connection_call(
        self->session_bus,
        "org.freedesktop.Notifications",
        "/org/freedesktop/Notifications",
        "org.freedesktop.Notifications",
        "Notify",
        params,
        G_VARIANT_TYPE("(u)"),
        G_DBUS_CALL_FLAGS_NONE,
        -1,
        nullptr,
        on_notify_done,
        self->notify_request);
}

void step_media_volume(ThinTail *self, int direction)
{
    if (!self->audio_ready || self->context == nullptr
        || self->sink_index == PA_INVALID_INDEX)
        return;
    self->volume_percent = std::clamp(
        self->volume_percent + direction * kVolumeStep, 0, 100);
    update_volume_widgets(self, self->volume_percent, self->sink_muted);
    apply_volume(self, self->volume_percent);
    send_volume_notification(self);
}

void toggle_media_mute(ThinTail *self)
{
    if (!self->audio_ready || self->context == nullptr
        || self->sink_index == PA_INVALID_INDEX)
        return;
    self->sink_muted = !self->sink_muted;
    update_volume_widgets(self, self->volume_percent, self->sink_muted);
    pa_operation *op = pa_context_set_sink_mute_by_index(
        self->context, self->sink_index, self->sink_muted ? 1 : 0,
        nullptr, nullptr);
    if (op != nullptr)
        pa_operation_unref(op);
    send_volume_notification(self);
}

void on_media_volume_up(const char *, void *user_data)
{
    step_media_volume(static_cast<ThinTail *>(user_data), 1);
}

void on_media_volume_down(const char *, void *user_data)
{
    step_media_volume(static_cast<ThinTail *>(user_data), -1);
}

void on_media_mute(const char *, void *user_data)
{
    toggle_media_mute(static_cast<ThinTail *>(user_data));
}

void connect_media_keys(ThinTail *self)
{
    static bool keybinder_ready = false;
    if (!keybinder_ready) {
        keybinder_init();
        keybinder_ready = true;
    }
    if (!keybinder_supported())
        return;
    keybinder_bind("XF86AudioRaiseVolume", on_media_volume_up, self);
    keybinder_bind("XF86AudioLowerVolume", on_media_volume_down, self);
    keybinder_bind("XF86AudioMute", on_media_mute, self);
}

void disconnect_media_keys()
{
    keybinder_unbind("XF86AudioRaiseVolume", on_media_volume_up);
    keybinder_unbind("XF86AudioLowerVolume", on_media_volume_down);
    keybinder_unbind("XF86AudioMute", on_media_mute);
}

void on_session_bus_ready(GObject *, GAsyncResult *result, gpointer user_data)
{
    auto *request = static_cast<AsyncRequest *>(user_data);
    ThinTail *self = request->self;
    if (self != nullptr && self->session_bus_request == request)
        self->session_bus_request = nullptr;
    delete request;

    GError *error = nullptr;
    GDBusConnection *bus = g_bus_get_finish(result, &error);
    if (error != nullptr)
        g_error_free(error);
    if (self == nullptr) {
        if (bus != nullptr)
            g_object_unref(bus);
        return;
    }
    if (bus == nullptr)
        return;
    self->session_bus = bus;
    if (self->notify_pending) {
        self->notify_pending = false;
        send_volume_notification(self);
    }
}

void connect_session_bus(ThinTail *self)
{
    self->session_bus_request = new AsyncRequest{self};
    g_bus_get(G_BUS_TYPE_SESSION, nullptr, on_session_bus_ready,
              self->session_bus_request);
}

GtkWidget *create_volume_controls(ThinTail *self)
{
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    self->mute_button = gtk_toggle_button_new();
    self->mute_image = gtk_image_new_from_icon_name(
        "audio-volume-muted-symbolic", GTK_ICON_SIZE_BUTTON);
    gtk_container_add(GTK_CONTAINER(self->mute_button), self->mute_image);
    gtk_widget_set_tooltip_text(self->mute_button, "Mute");
    gtk_widget_set_valign(self->mute_button, GTK_ALIGN_CENTER);

    self->volume_slider = gtk_scale_new_with_range(
        GTK_ORIENTATION_HORIZONTAL, 0, 100, 1);
    gtk_scale_set_draw_value(GTK_SCALE(self->volume_slider), FALSE);
    gtk_range_set_increments(GTK_RANGE(self->volume_slider), kVolumeStep, kVolumeStep);
    gtk_widget_set_hexpand(self->volume_slider, TRUE);
    gtk_widget_set_valign(self->volume_slider, GTK_ALIGN_CENTER);
    set_slider_tooltip(self->volume_slider, "Volume", 0, false);

    self->device_menu = gtk_menu_new();
    self->device_button = gtk_menu_button_new();
    gtk_menu_button_set_popup(GTK_MENU_BUTTON(self->device_button), self->device_menu);
    gtk_button_set_relief(GTK_BUTTON(self->device_button), GTK_RELIEF_NONE);
    gtk_widget_set_tooltip_text(self->device_button, "Output device");
    gtk_widget_set_valign(self->device_button, GTK_ALIGN_CENTER);
    gtk_widget_set_no_show_all(self->device_button, TRUE);
    gtk_widget_set_visible(self->device_button, FALSE);

    gtk_box_pack_start(GTK_BOX(row), self->mute_button, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), self->volume_slider, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(row), self->device_button, FALSE, FALSE, 0);

    g_signal_connect(self->volume_slider, "value-changed",
                     G_CALLBACK(on_volume_changed), self);
    g_signal_connect(self->mute_button, "toggled",
                     G_CALLBACK(on_mute_toggled), self);
    update_volume_controls(self);
    return row;
}

bool read_sysfs_int(const std::string &path, int &value)
{
    gchar *contents = nullptr;
    if (!g_file_get_contents(path.c_str(), &contents, nullptr, nullptr))
        return false;
    char *end = nullptr;
    const gint64 parsed = g_ascii_strtoll(contents, &end, 10);
    const bool ok = end != contents && parsed >= 0 && parsed <= G_MAXINT;
    g_free(contents);
    if (!ok)
        return false;
    value = static_cast<int>(parsed);
    return true;
}

bool read_sysfs_string(const std::string &path, std::string &value)
{
    gchar *contents = nullptr;
    if (!g_file_get_contents(path.c_str(), &contents, nullptr, nullptr))
        return false;
    value = contents;
    g_free(contents);
    while (!value.empty()
           && (value.back() == '\n' || value.back() == '\r' || value.back() == ' ')) {
        value.pop_back();
    }
    return true;
}

bool find_backlight(BacklightInfo &best)
{
    GDir *dir = g_dir_open("/sys/class/backlight", 0, nullptr);
    if (dir == nullptr)
        return false;

    bool found = false;
    while (const gchar *entry = g_dir_read_name(dir)) {
        const std::string base = std::string("/sys/class/backlight/") + entry;
        if (!g_file_test(base.c_str(), G_FILE_TEST_IS_DIR))
            continue;

        BacklightInfo info;
        info.name = entry;
        if (!read_sysfs_int(base + "/max_brightness", info.max_brightness)
            || info.max_brightness <= 0
            || !read_sysfs_int(base + "/brightness", info.brightness))
            continue;

        std::string type;
        read_sysfs_string(base + "/type", type);
        if (g_str_has_prefix(type.c_str(), "raw"))
            info.priority = 0;
        else if (g_str_has_prefix(type.c_str(), "platform"))
            info.priority = 1;
        else if (g_str_has_prefix(type.c_str(), "firmware"))
            info.priority = 2;

        if (!found || info.priority < best.priority
            || (info.priority == best.priority && info.name < best.name)) {
            best = info;
            found = true;
        }
    }
    g_dir_close(dir);
    return found;
}

int brightness_percent_for_raw(int raw, int max)
{
    if (max <= 0)
        return kMinBrightness;
    const int percent = static_cast<int>(
        (static_cast<int64_t>(raw) * 100 + max / 2) / max);
    return std::clamp(percent, kMinBrightness, 100);
}

int brightness_raw_for_percent(int percent, int max)
{
    const int clamped = std::clamp(percent, kMinBrightness, 100);
    const int raw = static_cast<int>(
        (static_cast<int64_t>(clamped) * max + 50) / 100);
    return std::clamp(raw, 1, max);
}

void update_brightness_widgets(ThinTail *self, int percent)
{
    self->brightness_percent = std::clamp(percent, kMinBrightness, 100);
    self->brightness_syncing = true;
    gtk_range_set_value(GTK_RANGE(self->brightness_slider), self->brightness_percent);
    set_slider_tooltip(self->brightness_slider, "Brightness",
                       self->brightness_percent, false);
    self->brightness_syncing = false;
}

void apply_brightness(ThinTail *self, int percent)
{
    if (!self->has_backlight || self->backlight_max <= 0 || self->system_bus == nullptr)
        return;
    const uint32_t raw = static_cast<uint32_t>(
        brightness_raw_for_percent(percent, self->backlight_max));
    g_dbus_connection_call(
        self->system_bus,
        "org.freedesktop.login1",
        "/org/freedesktop/login1/session/auto",
        "org.freedesktop.login1.Session",
        "SetBrightness",
        g_variant_new("(ssu)", "backlight", self->backlight_name.c_str(), raw),
        nullptr, G_DBUS_CALL_FLAGS_NONE, -1, nullptr, nullptr, nullptr);
}

gboolean on_brightness_changed(GtkRange *range, gpointer user_data)
{
    auto *self = static_cast<ThinTail *>(user_data);
    if (self->brightness_syncing)
        return TRUE;

    const int percent = std::clamp(
        static_cast<int>(gtk_range_get_value(range) + 0.5),
        kMinBrightness, 100);
    self->brightness_percent = percent;
    set_slider_tooltip(self->brightness_slider, "Brightness", percent, TRUE);
    apply_brightness(self, percent);
    return TRUE;
}

bool uevent_matches_backlight(const char *buf, ssize_t size, const std::string &name)
{
    if (size <= 0 || !g_str_has_prefix(buf, "change@"))
        return false;

    const std::string suffix = "/" + name;
    bool subsystem_match = false;
    bool device_match = false;
    const char *token = buf;
    const char *end = buf + size;
    while (token < end) {
        const gsize length = strnlen(token, static_cast<size_t>(end - token));
        if (length == 0)
            break;
        const std::string_view value(token, length);
        if (value == "SUBSYSTEM=backlight")
            subsystem_match = true;
        else if (value.rfind("DEVPATH=", 0) == 0
                 && value.size() >= suffix.size()
                 && value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0)
            device_match = true;
        token += length + 1;
    }
    return subsystem_match && device_match;
}

gboolean on_uevent_event(gint fd, GIOCondition, gpointer user_data)
{
    auto *self = static_cast<ThinTail *>(user_data);
    bool changed = false;
    char buf[4096];
    for (;;) {
        const ssize_t n = recv(fd, buf, sizeof(buf), MSG_DONTWAIT);
        if (n <= 0)
            break;
        if (uevent_matches_backlight(buf, n, self->backlight_name))
            changed = true;
    }

    if (changed) {
        int raw = 0;
        const std::string path = "/sys/class/backlight/" + self->backlight_name
            + "/brightness";
        if (read_sysfs_int(path, raw)) {
            update_brightness_widgets(
                self, brightness_percent_for_raw(raw, self->backlight_max));
        }
    }
    return TRUE;
}

void init_brightness(ThinTail *self)
{
    BacklightInfo info;
    if (!find_backlight(info)) {
        gtk_widget_set_visible(self->brightness_row, FALSE);
        return;
    }

    self->has_backlight = true;
    self->backlight_name = info.name;
    self->backlight_max = info.max_brightness;

    const int fd = socket(AF_NETLINK,
                          SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC,
                          NETLINK_KOBJECT_UEVENT);
    if (fd >= 0) {
        struct sockaddr_nl address = {};
        address.nl_family = AF_NETLINK;
        address.nl_groups = 1;
        if (bind(fd, reinterpret_cast<struct sockaddr *>(&address),
                 sizeof(address)) == 0) {
            const guint id = g_unix_fd_add(fd, G_IO_IN, on_uevent_event, self);
            if (id != 0) {
                self->uevent_fd = fd;
                self->uevent_watch_id = id;
            } else {
                close(fd);
            }
        } else {
            close(fd);
        }
    }

    update_brightness_widgets(
        self, brightness_percent_for_raw(info.brightness, info.max_brightness));
    gtk_widget_set_visible(self->brightness_row, TRUE);
}

GtkWidget *create_brightness_controls(ThinTail *self)
{
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_widget_set_no_show_all(row, TRUE);
    gtk_widget_set_visible(row, FALSE);

    GtkWidget *icon = gtk_button_new();
    GtkWidget *icon_image = gtk_image_new_from_icon_name(
        "display-brightness-symbolic", GTK_ICON_SIZE_BUTTON);
    gtk_container_add(GTK_CONTAINER(icon), icon_image);
    gtk_widget_set_valign(icon, GTK_ALIGN_CENTER);
    gtk_widget_set_can_focus(icon, FALSE);
    gtk_widget_set_tooltip_text(icon, "Brightness");
    if (self->mute_button != nullptr) {
        GtkSizeGroup *group = gtk_size_group_new(GTK_SIZE_GROUP_HORIZONTAL);
        gtk_size_group_add_widget(group, self->mute_button);
        gtk_size_group_add_widget(group, icon);
        g_object_unref(group);
    }

    self->brightness_slider = gtk_scale_new_with_range(
        GTK_ORIENTATION_HORIZONTAL, kMinBrightness, 100, 1);
    gtk_scale_set_draw_value(GTK_SCALE(self->brightness_slider), FALSE);
    gtk_range_set_increments(GTK_RANGE(self->brightness_slider), 5, 5);
    gtk_widget_set_hexpand(self->brightness_slider, TRUE);
    gtk_widget_set_valign(self->brightness_slider, GTK_ALIGN_CENTER);

    gtk_box_pack_start(GTK_BOX(row), icon, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), self->brightness_slider, TRUE, TRUE, 0);
    gtk_widget_show_all(icon);
    gtk_widget_show(self->brightness_slider);

    g_signal_connect(self->brightness_slider, "value-changed",
                     G_CALLBACK(on_brightness_changed), self);
    return row;
}

const char *battery_state_text(uint32_t state)
{
    switch (state) {
    case 1:
        return "Charging";
    case 2:
        return "Discharging";
    case 3:
        return "Empty";
    case 4:
        return "Fully charged";
    case 5:
        return "Pending charge";
    case 6:
        return "Pending discharge";
    default:
        return "Unknown";
    }
}

std::string format_duration(int64_t seconds)
{
    const int64_t total_minutes = seconds / 60;
    const int64_t hours = total_minutes / 60;
    const int64_t minutes = total_minutes % 60;
    if (total_minutes == 0)
        return "less than a minute";
    if (hours > 0) {
        std::string text = std::to_string(hours) + " h";
        if (minutes > 0)
            text += " " + std::to_string(minutes) + " min";
        return text;
    }
    return std::to_string(total_minutes) + " min";
}

std::string battery_icon_name(int percent, uint32_t state)
{
    const int level = (std::clamp(percent, 0, 100) / 10) * 10;
    if (state == 1)
        return "battery-level-" + std::to_string(level) + "-charging-symbolic";
    if (state == 4)
        return "battery-level-100-charged-symbolic";
    return "battery-level-" + std::to_string(level) + "-symbolic";
}

void update_battery_from_proxy(ThinTail *self)
{
    bool present = false;
    double percentage = 0;
    uint32_t state = 0;
    int64_t time_to_empty = 0;
    int64_t time_to_full = 0;

    GDBusProxy *proxy = self->battery_proxy;
    if (proxy != nullptr) {
        if (GVariant *v = g_dbus_proxy_get_cached_property(proxy, "IsPresent")) {
            if (g_variant_is_of_type(v, G_VARIANT_TYPE_BOOLEAN))
                present = g_variant_get_boolean(v);
            g_variant_unref(v);
        }
        if (GVariant *v = g_dbus_proxy_get_cached_property(proxy, "Percentage")) {
            if (g_variant_is_of_type(v, G_VARIANT_TYPE_DOUBLE))
                percentage = g_variant_get_double(v);
            g_variant_unref(v);
        }
        if (GVariant *v = g_dbus_proxy_get_cached_property(proxy, "State")) {
            if (g_variant_is_of_type(v, G_VARIANT_TYPE_UINT32))
                state = g_variant_get_uint32(v);
            g_variant_unref(v);
        }
        if (GVariant *v = g_dbus_proxy_get_cached_property(proxy, "TimeToEmpty")) {
            if (g_variant_is_of_type(v, G_VARIANT_TYPE_INT64))
                time_to_empty = g_variant_get_int64(v);
            g_variant_unref(v);
        }
        if (GVariant *v = g_dbus_proxy_get_cached_property(proxy, "TimeToFull")) {
            if (g_variant_is_of_type(v, G_VARIANT_TYPE_INT64))
                time_to_full = g_variant_get_int64(v);
            g_variant_unref(v);
        }
    }

    self->battery_present = present;
    if (!present) {
        if (self->battery_button != nullptr)
            gtk_widget_set_visible(self->battery_button, FALSE);
        if (self->battery_panel_icon != nullptr)
            gtk_widget_set_visible(self->battery_panel_icon, FALSE);
        if (self->battery_panel_label != nullptr)
            gtk_widget_set_visible(self->battery_panel_label, FALSE);
        update_panel_tooltip(self);
        return;
    }

    const int percent = std::clamp(
        static_cast<int>(percentage + 0.5), 0, 100);
    self->battery_percent = percent;
    update_panel_tooltip(self);
    const std::string text = std::to_string(percent) + "%";
    const std::string status = "Battery " + text + " - "
        + battery_state_text(state);
    const std::string icon = battery_icon_name(percent, state);

    std::string time_text;
    if (state == 1 && time_to_full > 0) {
        time_text = format_duration(time_to_full) + " until full";
    } else if (state == 2 && time_to_empty > 0) {
        time_text = format_duration(time_to_empty) + " remaining";
    }
    const std::string tooltip = time_text.empty() ? status : time_text;

    if (self->battery_icon != nullptr)
        gtk_image_set_from_icon_name(GTK_IMAGE(self->battery_icon), icon.c_str(),
                                     GTK_ICON_SIZE_BUTTON);
    if (self->battery_button_label != nullptr)
        gtk_label_set_text(GTK_LABEL(self->battery_button_label), text.c_str());
    if (self->battery_button != nullptr) {
        gtk_widget_set_tooltip_text(self->battery_button, tooltip.c_str());
        gtk_widget_set_visible(self->battery_button, TRUE);
    }
    if (self->battery_panel_icon != nullptr) {
        gtk_image_set_from_icon_name(GTK_IMAGE(self->battery_panel_icon), icon.c_str(),
                                     GTK_ICON_SIZE_BUTTON);
        gtk_widget_set_visible(self->battery_panel_icon, TRUE);
    }
    if (self->battery_panel_label != nullptr) {
        gtk_label_set_text(GTK_LABEL(self->battery_panel_label), text.c_str());
        gtk_widget_set_visible(self->battery_panel_label,
                               self->show_battery_percentage);
    }
}

void on_battery_properties_changed(GDBusProxy *, GVariant *, const gchar **,
                                   gpointer user_data)
{
    update_battery_from_proxy(static_cast<ThinTail *>(user_data));
}

void on_battery_proxy_ready(GObject *, GAsyncResult *result, gpointer user_data)
{
    auto *request = static_cast<AsyncRequest *>(user_data);
    ThinTail *self = request->self;
    if (self != nullptr && self->battery_request == request)
        self->battery_request = nullptr;
    delete request;

    GError *error = nullptr;
    GDBusProxy *proxy = g_dbus_proxy_new_finish(result, &error);
    if (error != nullptr)
        g_error_free(error);

    if (self == nullptr) {
        if (proxy != nullptr)
            g_object_unref(proxy);
        return;
    }
    if (proxy == nullptr) {
        update_battery_from_proxy(self);
        return;
    }

    self->battery_proxy = proxy;
    self->battery_changed_id = g_signal_connect(
        proxy, "g-properties-changed",
        G_CALLBACK(on_battery_properties_changed), self);
    update_battery_from_proxy(self);
}

void on_system_bus_ready(GObject *, GAsyncResult *result, gpointer user_data)
{
    auto *request = static_cast<AsyncRequest *>(user_data);
    ThinTail *self = request->self;
    if (self != nullptr && self->bus_request == request)
        self->bus_request = nullptr;
    delete request;

    GError *error = nullptr;
    GDBusConnection *bus = g_bus_get_finish(result, &error);
    if (error != nullptr)
        g_error_free(error);

    if (self == nullptr) {
        if (bus != nullptr)
            g_object_unref(bus);
        return;
    }
    if (bus == nullptr)
        return;

    self->system_bus = bus;
    self->battery_request = new AsyncRequest{self};
    g_dbus_proxy_new(
        self->system_bus,
        G_DBUS_PROXY_FLAGS_NONE,
        nullptr,
        "org.freedesktop.UPower",
        "/org/freedesktop/UPower/devices/DisplayDevice",
        "org.freedesktop.UPower.Device",
        nullptr,
        on_battery_proxy_ready,
        self->battery_request);
}

void connect_system_bus(ThinTail *self)
{
    self->bus_request = new AsyncRequest{self};
    g_bus_get(G_BUS_TYPE_SYSTEM, nullptr, on_system_bus_ready, self->bus_request);
}

void on_battery_clicked(GtkButton *, gpointer user_data)
{
    hide_popup(static_cast<ThinTail *>(user_data));
    g_spawn_command_line_async("xfce4-power-manager-settings", nullptr);
}

GtkWidget *create_battery_button(ThinTail *self)
{
    self->battery_button = gtk_button_new();
    gtk_widget_set_halign(self->battery_button, GTK_ALIGN_START);
    gtk_widget_set_no_show_all(self->battery_button, TRUE);
    gtk_widget_set_visible(self->battery_button, FALSE);

    GtkWidget *content = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    self->battery_icon = gtk_image_new_from_icon_name(
        "battery-level-100-symbolic", GTK_ICON_SIZE_BUTTON);
    self->battery_button_label = gtk_label_new("");
    gtk_box_pack_start(GTK_BOX(content), self->battery_icon, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(content), self->battery_button_label, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(self->battery_button), content);
    gtk_widget_show_all(content);
    g_signal_connect(self->battery_button, "clicked", G_CALLBACK(on_battery_clicked), self);
    return self->battery_button;
}

/* Wi-Fi */

ThinTail *wifi_self_from_owner(gpointer owner)
{
    if (owner == nullptr)
        return nullptr;
    return static_cast<ThinTail *>(
        g_object_get_data(G_OBJECT(owner), "thintail-self"));
}

void wifi_free_action(gpointer data)
{
    delete static_cast<WifiAction *>(data);
}

WifiAction *wifi_action(GtkWidget *widget, ThinTail *self, const std::string &ssid)
{
    auto *action = new WifiAction{self, ssid};
    g_object_set_data_full(G_OBJECT(widget), "wifi-action", action, wifi_free_action);
    return action;
}

std::string wifi_display_ssid(const std::string &raw)
{
    if (raw.empty())
        return "(hidden)";
    gchar *valid = g_utf8_make_valid(raw.data(), static_cast<gssize>(raw.size()));
    std::string out = valid != nullptr ? valid : raw;
    g_free(valid);
    return out;
}

std::string ap_ssid(NMAccessPoint *ap)
{
    if (ap == nullptr)
        return {};
    GBytes *bytes = nm_access_point_get_ssid(ap);
    if (bytes == nullptr)
        return {};
    gsize length = 0;
    gconstpointer data = g_bytes_get_data(bytes, &length);
    if (data == nullptr || length == 0)
        return {};
    return std::string(static_cast<const char *>(data), length);
}

bool connection_wifi_ssid(NMConnection *conn, std::string &out)
{
    if (conn == nullptr)
        return false;
    NMSettingWireless *wireless = nm_connection_get_setting_wireless(conn);
    if (wireless == nullptr)
        return false;
    GBytes *bytes = nm_setting_wireless_get_ssid(wireless);
    if (bytes == nullptr)
        return false;
    gsize length = 0;
    gconstpointer data = g_bytes_get_data(bytes, &length);
    if (data == nullptr || length == 0)
        return false;
    out.assign(static_cast<const char *>(data), length);
    return true;
}

void ap_security(NMAccessPoint *ap, bool &secure, bool &wep, bool &sae_only)
{
    const guint32 flags = nm_access_point_get_flags(ap);
    const guint32 wpa = nm_access_point_get_wpa_flags(ap);
    const guint32 rsn = nm_access_point_get_rsn_flags(ap);
    const guint32 km = (wpa | rsn)
        & (NM_802_11_AP_SEC_KEY_MGMT_PSK | NM_802_11_AP_SEC_KEY_MGMT_802_1X
           | NM_802_11_AP_SEC_KEY_MGMT_SAE | NM_802_11_AP_SEC_KEY_MGMT_OWE
           | NM_802_11_AP_SEC_KEY_MGMT_OWE_TM
           | NM_802_11_AP_SEC_KEY_MGMT_EAP_SUITE_B_192);
    secure = (flags & NM_802_11_AP_FLAGS_PRIVACY) != 0 || (wpa | rsn) != 0;
    wep = secure && km == 0;
    sae_only = (km & NM_802_11_AP_SEC_KEY_MGMT_SAE) != 0
        && (km & (NM_802_11_AP_SEC_KEY_MGMT_PSK
                  | NM_802_11_AP_SEC_KEY_MGMT_802_1X)) == 0;
}

const char *wifi_signal_icon(uint8_t strength)
{
    if (strength >= 80)
        return "network-wireless-signal-excellent-symbolic";
    if (strength >= 60)
        return "network-wireless-signal-good-symbolic";
    if (strength >= 40)
        return "network-wireless-signal-ok-symbolic";
    if (strength >= 20)
        return "network-wireless-signal-weak-symbolic";
    return "network-wireless-signal-none-symbolic";
}

bool wifi_auth_reason(NMDeviceStateReason reason)
{
    switch (reason) {
    case NM_DEVICE_STATE_REASON_NO_SECRETS:
    case NM_DEVICE_STATE_REASON_SUPPLICANT_DISCONNECT:
    case NM_DEVICE_STATE_REASON_SUPPLICANT_CONFIG_FAILED:
    case NM_DEVICE_STATE_REASON_SUPPLICANT_FAILED:
    case NM_DEVICE_STATE_REASON_SUPPLICANT_TIMEOUT:
        return true;
    default:
        return false;
    }
}

bool wifi_device_auth_failure(ThinTail *self)
{
    if (self->nm_client == nullptr)
        return false;
    const GPtrArray *devices = nm_client_get_devices(self->nm_client);
    if (devices == nullptr)
        return false;
    for (guint i = 0; i < devices->len; ++i) {
        NMDevice *dev = NM_DEVICE(g_ptr_array_index(devices, i));
        if (!NM_IS_DEVICE_WIFI(dev))
            continue;
        if (nm_device_get_state(dev) == NM_DEVICE_STATE_FAILED
            && wifi_auth_reason(nm_device_get_state_reason(dev))) {
            return true;
        }
    }
    return false;
}

void remove_nm_async(ThinTail *self, NmAsync *req)
{
    if (self == nullptr)
        return;
    auto &list = self->nm_async;
    list.erase(std::remove(list.begin(), list.end(), req), list.end());
}

void delete_connection_async(ThinTail *self, const std::string &uuid);

void clear_wifi_pending(ThinTail *self)
{
    WifiPending &pending = self->wifi_pending;
    if (pending.active_conn != nullptr) {
        if (pending.active_handler != 0)
            g_signal_handler_disconnect(pending.active_conn, pending.active_handler);
        g_object_unref(pending.active_conn);
    }
    pending = WifiPending{};
}

void succeed_wifi_pending(ThinTail *self)
{
    clear_wifi_pending(self);
    self->password_prompt = false;
    self->password_error.clear();
    self->password_ssid.clear();
    self->wifi_error.clear();
}

void fail_wifi_pending(ThinTail *self, bool wrong_password)
{
    WifiPending &pending = self->wifi_pending;
    if (!pending.active)
        return;
    const std::string ssid = pending.ssid;
    const bool attempted = pending.password_attempted;
    const std::string created_uuid = pending.created_uuid;
    clear_wifi_pending(self);

    if (!created_uuid.empty())
        delete_connection_async(self, created_uuid);

    if (attempted) {
        self->password_ssid = ssid;
        self->password_prompt = true;
        self->password_error = wrong_password ? "Wrong password" : "Connection failed";
        if (self->password_entry != nullptr)
            gtk_entry_set_text(GTK_ENTRY(self->password_entry), "");
    } else {
        self->password_prompt = false;
        self->wifi_error = "Could not connect to " + wifi_display_ssid(ssid);
    }
}

void poll_pending_state(ThinTail *self)
{
    WifiPending &pending = self->wifi_pending;
    if (!pending.active || pending.active_conn == nullptr)
        return;
    const NMActiveConnectionState state =
        nm_active_connection_get_state(pending.active_conn);
    if (state == NM_ACTIVE_CONNECTION_STATE_ACTIVATED) {
        succeed_wifi_pending(self);
        return;
    }
    if (state == NM_ACTIVE_CONNECTION_STATE_DEACTIVATED) {
        bool wrong = false;
        if (pending.password_attempted) {
            const NMActiveConnectionStateReason reason =
                nm_active_connection_get_state_reason(pending.active_conn);
            wrong = reason != NM_ACTIVE_CONNECTION_STATE_REASON_USER_DISCONNECTED
                && reason != NM_ACTIVE_CONNECTION_STATE_REASON_CONNECTION_REMOVED;
            if (!wrong && wifi_device_auth_failure(self))
                wrong = true;
        }
        fail_wifi_pending(self, wrong);
    }
}

void on_pending_active_state(GObject *object, GParamSpec *, gpointer user_data)
{
    auto *self = static_cast<ThinTail *>(user_data);
    if (!self->wifi_pending.active
        || self->wifi_pending.active_conn != NM_ACTIVE_CONNECTION(object)) {
        return;
    }
    poll_pending_state(self);
    update_wifi_ui(self);
}

void delete_connection_async(ThinTail *self, const std::string &uuid)
{
    if (self->nm_client == nullptr || uuid.empty())
        return;
    NMRemoteConnection *conn =
        nm_client_get_connection_by_uuid(self->nm_client, uuid.c_str());
    if (conn == nullptr)
        return;
    auto *req = new NmAsync{};
    req->self = self;
    req->kind = NmAsyncKind::Delete;
    req->object = G_OBJECT(g_object_ref(conn));
    self->nm_async.push_back(req);
    nm_remote_connection_delete_async(conn, nullptr, [](GObject *, GAsyncResult *result,
                                                        gpointer data) {
        auto *r = static_cast<NmAsync *>(data);
        ThinTail *self = r->self;
        GObject *object = r->object;
        if (self != nullptr)
            remove_nm_async(self, r);
        GError *error = nullptr;
        nm_remote_connection_delete_finish(NM_REMOTE_CONNECTION(object), result, &error);
        if (error != nullptr)
            g_error_free(error);
        g_object_unref(object);
        delete r;
        if (self != nullptr)
            update_wifi_ui(self);
    }, req);
}

void on_deactivate_done(GObject *, GAsyncResult *result, gpointer data)
{
    auto *req = static_cast<NmAsync *>(data);
    ThinTail *self = req->self;
    GObject *client_obj = req->object;
    GObject *extra = req->extra;
    if (self != nullptr)
        remove_nm_async(self, req);
    GError *error = nullptr;
    nm_client_deactivate_connection_finish(NM_CLIENT(client_obj), result, &error);
    if (error != nullptr)
        g_error_free(error);
    g_object_unref(client_obj);
    if (extra != nullptr)
        g_object_unref(extra);
    delete req;
    if (self != nullptr)
        update_wifi_ui(self);
}

void deactivate_connection_async(ThinTail *self, NMActiveConnection *active)
{
    if (self->nm_client == nullptr || active == nullptr)
        return;
    auto *req = new NmAsync{};
    req->self = self;
    req->kind = NmAsyncKind::Deactivate;
    req->object = G_OBJECT(g_object_ref(self->nm_client));
    req->extra = G_OBJECT(g_object_ref(active));
    self->nm_async.push_back(req);
    nm_client_deactivate_connection_async(
        self->nm_client, active, nullptr, on_deactivate_done, req);
}

void on_scan_done(GObject *, GAsyncResult *result, gpointer data)
{
    auto *req = static_cast<NmAsync *>(data);
    ThinTail *self = req->self;
    GObject *object = req->object;
    if (self != nullptr)
        remove_nm_async(self, req);
    GError *error = nullptr;
    nm_device_wifi_request_scan_finish(NM_DEVICE_WIFI(object), result, &error);
    if (error != nullptr)
        g_error_free(error);
    g_object_unref(object);
    delete req;
    if (self != nullptr)
        update_wifi_ui(self);
}

void on_activate_ready(GObject *, GAsyncResult *result, gpointer data)
{
    auto *req = static_cast<NmAsync *>(data);
    ThinTail *self = req->self;
    GObject *client_obj = req->object;
    const std::string ssid = req->ssid;
    const bool attempted = req->password_attempted;
    if (self != nullptr)
        remove_nm_async(self, req);
    delete req;

    NMClient *client = NM_CLIENT(client_obj);
    GError *error = nullptr;
    NMActiveConnection *active =
        nm_client_add_and_activate_connection_finish(client, result, &error);
    if (error != nullptr)
        g_error_free(error);

    const bool matched = self != nullptr && self->wifi_pending.active
        && self->wifi_pending.ssid == ssid;
    if (active == nullptr || error != nullptr) {
        if (matched)
            fail_wifi_pending(self, attempted);
        if (active != nullptr)
            g_object_unref(active);
        g_object_unref(client_obj);
        if (self != nullptr)
            update_wifi_ui(self);
        return;
    }

    if (matched) {
        WifiPending &pending = self->wifi_pending;
        pending.active_conn = g_object_ref(active);
        const NMActiveConnectionState state =
            nm_active_connection_get_state(active);
        if (state == NM_ACTIVE_CONNECTION_STATE_ACTIVATED) {
            succeed_wifi_pending(self);
        } else if (state == NM_ACTIVE_CONNECTION_STATE_DEACTIVATED) {
            fail_wifi_pending(self, attempted);
        } else {
            pending.active_handler = g_signal_connect(
                active, "notify::state", G_CALLBACK(on_pending_active_state), self);
        }
    }
    g_object_unref(active);
    g_object_unref(client_obj);
    if (self != nullptr)
        update_wifi_ui(self);
}

NMRemoteConnection *find_saved_connection(ThinTail *self, const std::string &ssid)
{
    if (self->nm_client == nullptr)
        return nullptr;
    const GPtrArray *connections = nm_client_get_connections(self->nm_client);
    if (connections == nullptr)
        return nullptr;
    for (guint i = 0; i < connections->len; ++i) {
        auto *conn = NM_REMOTE_CONNECTION(g_ptr_array_index(connections, i));
        std::string raw;
        if (connection_wifi_ssid(NM_CONNECTION(conn), raw) && raw == ssid)
            return conn;
    }
    return nullptr;
}

NMConnection *build_wifi_connection(const WifiNetwork &net,
                                    const std::string &password)
{
    NMConnection *conn = nm_simple_connection_new();

    NMSettingConnection *connection = NM_SETTING_CONNECTION(nm_setting_connection_new());
    gchar *uuid = g_uuid_string_random();
    g_object_set(connection,
                 NM_SETTING_CONNECTION_ID, net.display.c_str(),
                 NM_SETTING_CONNECTION_UUID, uuid,
                 NM_SETTING_CONNECTION_TYPE, "802-11-wireless",
                 nullptr);
    g_free(uuid);
    nm_connection_add_setting(conn, NM_SETTING(connection));

    NMSettingWireless *wireless = NM_SETTING_WIRELESS(nm_setting_wireless_new());
    GBytes *ssid = g_bytes_new(net.ssid.data(), net.ssid.size());
    g_object_set(wireless,
                 NM_SETTING_WIRELESS_SSID, ssid,
                 NM_SETTING_WIRELESS_MODE, NM_SETTING_WIRELESS_MODE_INFRA,
                 nullptr);
    g_bytes_unref(ssid);
    nm_connection_add_setting(conn, NM_SETTING(wireless));

    if (net.secure && !password.empty()) {
        NMSettingWirelessSecurity *security =
            NM_SETTING_WIRELESS_SECURITY(nm_setting_wireless_security_new());
        if (net.wep) {
            g_object_set(security,
                         NM_SETTING_WIRELESS_SECURITY_KEY_MGMT, "none",
                         NM_SETTING_WIRELESS_SECURITY_WEP_KEY0, password.c_str(),
                         NM_SETTING_WIRELESS_SECURITY_WEP_KEY_TYPE,
                         NM_WEP_KEY_TYPE_PASSPHRASE,
                         nullptr);
        } else {
            g_object_set(security,
                         NM_SETTING_WIRELESS_SECURITY_KEY_MGMT,
                         net.sae_only ? "sae" : "wpa-psk",
                         NM_SETTING_WIRELESS_SECURITY_PSK, password.c_str(),
                         nullptr);
        }
        nm_connection_add_setting(conn, NM_SETTING(security));
    }

    NMSettingIPConfig *ip4 = NM_SETTING_IP_CONFIG(nm_setting_ip4_config_new());
    g_object_set(ip4,
                 NM_SETTING_IP_CONFIG_METHOD, NM_SETTING_IP4_CONFIG_METHOD_AUTO,
                 nullptr);
    nm_connection_add_setting(conn, NM_SETTING(ip4));
    return conn;
}

NMDevice *find_wifi_device(ThinTail *self, const std::string &device_path)
{
    if (self->nm_client == nullptr)
        return nullptr;
    const GPtrArray *devices = nm_client_get_devices(self->nm_client);
    if (devices == nullptr)
        return nullptr;
    NMDevice *fallback = nullptr;
    for (guint i = 0; i < devices->len; ++i) {
        NMDevice *dev = NM_DEVICE(g_ptr_array_index(devices, i));
        if (!NM_IS_DEVICE_WIFI(dev))
            continue;
        if (fallback == nullptr)
            fallback = dev;
        const char *path = nm_object_get_path(NM_OBJECT(dev));
        if (!device_path.empty() && path != nullptr && device_path == path)
            return dev;
    }
    return fallback;
}

void start_activate_new(ThinTail *self, const WifiNetwork &net,
                        const std::string &password)
{
    NMDevice *dev = find_wifi_device(self, net.device_path);
    if (dev == nullptr || self->wifi_pending.active)
        return;
    if (net.secure && password.empty())
        return;
    NMConnection *conn = build_wifi_connection(net, password);
    if (conn == nullptr)
        return;
    const char *uuid_value = nm_connection_get_uuid(conn);
    const std::string uuid = uuid_value != nullptr ? uuid_value : "";

    clear_wifi_pending(self);
    self->wifi_error.clear();
    self->password_prompt = false;
    self->password_error.clear();

    WifiPending &pending = self->wifi_pending;
    pending.active = true;
    pending.ssid = net.ssid;
    pending.password_attempted = net.secure;
    pending.created_uuid = uuid;

    auto *req = new NmAsync{};
    req->self = self;
    req->kind = NmAsyncKind::ActivateNew;
    req->object = G_OBJECT(g_object_ref(self->nm_client));
    req->ssid = net.ssid;
    req->password_attempted = net.secure;
    req->uuid = uuid;
    self->nm_async.push_back(req);
    nm_client_add_and_activate_connection_async(
        self->nm_client, conn, dev,
        net.ap_path.empty() ? nullptr : net.ap_path.c_str(),
        nullptr, on_activate_ready, req);
    g_object_unref(conn);
    update_wifi_ui(self);
}

void prompt_wifi_password(ThinTail *self, const WifiNetwork &net)
{
    self->password_ssid = net.ssid;
    self->password_prompt = true;
    self->password_error.clear();
    self->wifi_error.clear();
    if (self->password_entry != nullptr)
        gtk_entry_set_text(GTK_ENTRY(self->password_entry), "");
    update_wifi_ui(self);
    if (self->password_entry != nullptr)
        gtk_widget_grab_focus(self->password_entry);
}

const WifiNetwork *find_network(ThinTail *self, const std::string &ssid)
{
    for (const WifiNetwork &net : self->wifi_networks) {
        if (net.ssid == ssid)
            return &net;
    }
    return nullptr;
}

void on_network_clicked(GtkButton *, gpointer user_data)
{
    auto *action = static_cast<WifiAction *>(user_data);
    ThinTail *self = action->self;
    if (self == nullptr || self->nm_client == nullptr
        || self->wifi_pending.active)
        return;
    const WifiNetwork *net = find_network(self, action->ssid);
    if (net == nullptr)
        return;
    if (net->saved) {
        NMRemoteConnection *conn = find_saved_connection(self, net->ssid);
        const char *uuid = conn != nullptr
            ? nm_connection_get_uuid(NM_CONNECTION(conn))
            : nullptr;
        if (uuid != nullptr && *uuid != '\0') {
            gchar *argv[] = {
                const_cast<gchar *>("nm-connection-editor"),
                const_cast<gchar *>("--edit"),
                const_cast<gchar *>(uuid),
                nullptr,
            };
            g_spawn_async(nullptr, argv, nullptr, G_SPAWN_SEARCH_PATH,
                          nullptr, nullptr, nullptr, nullptr);
            hide_popup(self);
            return;
        }
    }
    if (net->connected)
        return;
    if (net->secure)
        prompt_wifi_password(self, *net);
    else
        start_activate_new(self, *net, "");
}

void on_disconnect_clicked(GtkButton *, gpointer user_data)
{
    auto *action = static_cast<WifiAction *>(user_data);
    ThinTail *self = action->self;
    if (self == nullptr || self->nm_client == nullptr)
        return;
    const GPtrArray *active_list = nm_client_get_active_connections(self->nm_client);
    if (active_list == nullptr)
        return;
    for (guint i = 0; i < active_list->len; ++i) {
        auto *active = NM_ACTIVE_CONNECTION(g_ptr_array_index(active_list, i));
        if (g_strcmp0(nm_active_connection_get_connection_type(active),
                      "802-11-wireless") != 0)
            continue;
        NMRemoteConnection *conn = nm_active_connection_get_connection(active);
        std::string raw;
        if (conn != nullptr
            && connection_wifi_ssid(NM_CONNECTION(conn), raw)
            && raw == action->ssid) {
            deactivate_connection_async(self, active);
            return;
        }
    }
}

void on_forget_clicked(GtkButton *, gpointer user_data)
{
    auto *action = static_cast<WifiAction *>(user_data);
    ThinTail *self = action->self;
    if (self == nullptr || self->nm_client == nullptr)
        return;
    NMRemoteConnection *conn = find_saved_connection(self, action->ssid);
    if (conn == nullptr)
        return;
    const char *uuid = nm_connection_get_uuid(NM_CONNECTION(conn));
    if (uuid != nullptr)
        delete_connection_async(self, uuid);
}

void submit_wifi_password(ThinTail *self)
{
    if (self == nullptr || self->nm_client == nullptr
        || self->wifi_pending.active || self->password_ssid.empty())
        return;
    const char *text = gtk_entry_get_text(GTK_ENTRY(self->password_entry));
    const std::string password = text != nullptr ? text : "";
    if (password.empty()) {
        self->password_error = "Enter a password";
        update_wifi_ui(self);
        return;
    }
    const WifiNetwork *net = find_network(self, self->password_ssid);
    if (net == nullptr) {
        self->password_error = "Network not available";
        update_wifi_ui(self);
        return;
    }
    start_activate_new(self, *net, password);
}

void on_password_clicked(GtkButton *, gpointer user_data)
{
    submit_wifi_password(static_cast<ThinTail *>(user_data));
}

void on_password_activate(GtkEntry *, gpointer user_data)
{
    submit_wifi_password(static_cast<ThinTail *>(user_data));
}

void on_set_wireless_done(GObject *, GAsyncResult *result, gpointer data)
{
    auto *req = static_cast<NmAsync *>(data);
    ThinTail *self = req->self;
    GObject *object = req->object;
    if (self != nullptr)
        remove_nm_async(self, req);
    GError *error = nullptr;
    nm_client_dbus_set_property_finish(NM_CLIENT(object), result, &error);
    if (error != nullptr)
        g_error_free(error);
    g_object_unref(object);
    delete req;
    if (self != nullptr)
        update_wifi_ui(self);
}

void on_wifi_button_clicked(GtkButton *, gpointer user_data)
{
    auto *self = static_cast<ThinTail *>(user_data);
    if (self->nm_client == nullptr
        || !nm_client_wireless_hardware_get_enabled(self->nm_client))
        return;
    const bool enabled =
        nm_client_wireless_get_enabled(self->nm_client) != FALSE;
    const bool target = !enabled;
    if (!target) {
        if (self->wifi_pending.active)
            fail_wifi_pending(self, false);
        self->password_prompt = false;
        self->wifi_list_expanded = false;
    }
    auto *req = new NmAsync{};
    req->self = self;
    req->kind = NmAsyncKind::SetWireless;
    req->object = G_OBJECT(g_object_ref(self->nm_client));
    self->nm_async.push_back(req);
    nm_client_dbus_set_property(
        self->nm_client, NM_DBUS_PATH, NM_DBUS_INTERFACE,
        "WirelessEnabled", g_variant_new_boolean(target),
        -1, nullptr, on_set_wireless_done, req);
}

void on_wifi_arrow_toggled(GtkToggleButton *button, gpointer user_data)
{
    auto *self = static_cast<ThinTail *>(user_data);
    if (self->wifi_syncing)
        return;
    self->wifi_list_expanded = gtk_toggle_button_get_active(button);
    update_wifi_ui(self);
}

void collect_wifi_networks(ThinTail *self)
{
    self->wifi_networks.clear();
    if (self->nm_client == nullptr)
        return;

    std::map<std::string, std::string> saved;
    const GPtrArray *connections = nm_client_get_connections(self->nm_client);
    if (connections != nullptr) {
        for (guint i = 0; i < connections->len; ++i) {
            NMConnection *conn = NM_CONNECTION(g_ptr_array_index(connections, i));
            std::string raw;
            if (!connection_wifi_ssid(conn, raw))
                continue;
            if (saved.find(raw) == saved.end()) {
                const char *uuid = nm_connection_get_uuid(conn);
                saved[raw] = uuid != nullptr ? uuid : "";
            }
        }
    }

    std::map<std::string, WifiNetwork> best;
    const GPtrArray *devices = nm_client_get_devices(self->nm_client);
    if (devices != nullptr) {
        for (guint i = 0; i < devices->len; ++i) {
            NMDevice *dev = NM_DEVICE(g_ptr_array_index(devices, i));
            if (!NM_IS_DEVICE_WIFI(dev))
                continue;
            auto *wifi = NM_DEVICE_WIFI(dev);
            const char *device_path_value = nm_object_get_path(NM_OBJECT(dev));
            const std::string device_path =
                device_path_value != nullptr ? device_path_value : "";
            NMAccessPoint *active_ap =
                nm_device_wifi_get_active_access_point(wifi);
            const std::string active_raw = ap_ssid(active_ap);

            auto add_ap = [&](NMAccessPoint *ap) {
                const std::string raw = ap_ssid(ap);
                if (raw.empty())
                    return;
                WifiNetwork net;
                net.ssid = raw;
                net.display = wifi_display_ssid(raw);
                const char *path = nm_object_get_path(NM_OBJECT(ap));
                net.ap_path = path != nullptr ? path : "";
                net.device_path = device_path;
                net.strength = nm_access_point_get_strength(ap);
                ap_security(ap, net.secure, net.wep, net.sae_only);
                net.connected = !active_raw.empty() && active_raw == raw;
                auto it = best.find(raw);
                if (it == best.end() || net.strength > it->second.strength)
                    best[raw] = std::move(net);
            };

            const GPtrArray *aps = nm_device_wifi_get_access_points(wifi);
            if (aps != nullptr) {
                for (guint j = 0; j < aps->len; ++j)
                    add_ap(NM_ACCESS_POINT(g_ptr_array_index(aps, j)));
            }
            if (active_ap != nullptr && !active_raw.empty()
                && best.find(active_raw) == best.end()) {
                add_ap(active_ap);
            }
        }
    }

    for (auto &item : best) {
        WifiNetwork &net = item.second;
        auto it = saved.find(net.ssid);
        if (it != saved.end()) {
            net.saved = true;
            net.connection_uuid = it->second;
        }
        self->wifi_networks.push_back(std::move(net));
    }
    std::sort(self->wifi_networks.begin(), self->wifi_networks.end(),
              [](const WifiNetwork &a, const WifiNetwork &b) {
                  if (a.strength != b.strength)
                      return a.strength > b.strength;
                  return a.display < b.display;
              });
}

GtkWidget *create_network_row(ThinTail *self, const WifiNetwork &net)
{
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    GtkWidget *button = gtk_button_new();
    gtk_button_set_relief(GTK_BUTTON(button), GTK_RELIEF_NONE);
    gtk_widget_set_hexpand(button, TRUE);
    gtk_widget_set_tooltip_text(button, net.secure ? "Secured network" : "Open network");

    GtkWidget *content = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *signal_icon = gtk_image_new_from_icon_name(
        wifi_signal_icon(net.strength), GTK_ICON_SIZE_MENU);
    gtk_box_pack_start(GTK_BOX(content), signal_icon, FALSE, FALSE, 0);

    GtkWidget *text_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_hexpand(text_box, TRUE);
    GtkWidget *name_label = gtk_label_new(nullptr);
    gtk_label_set_xalign(GTK_LABEL(name_label), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(name_label), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(name_label), 14);
    gchar *escaped = g_markup_escape_text(net.display.c_str(), -1);
    std::string markup = net.connected
        ? std::string("<b>") + escaped + "</b>"
        : std::string(escaped);
    gtk_label_set_markup(GTK_LABEL(name_label), markup.c_str());
    g_free(escaped);
    gtk_box_pack_start(GTK_BOX(text_box), name_label, FALSE, FALSE, 0);

    const bool connecting = self->wifi_pending.active
        && self->wifi_pending.ssid == net.ssid;
    std::string status_text;
    if (connecting)
        status_text = "Connecting…";
    else if (net.connected)
        status_text = "Connected";
    GtkWidget *status_label = gtk_label_new(status_text.c_str());
    gtk_label_set_xalign(GTK_LABEL(status_label), 0.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(status_label),
                                "dim-label");
    gtk_widget_set_no_show_all(status_label, TRUE);
    gtk_widget_set_visible(status_label, !status_text.empty());
    gtk_box_pack_start(GTK_BOX(text_box), status_label, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(content), text_box, TRUE, TRUE, 0);

    if (net.secure) {
        GtkWidget *lock = gtk_image_new_from_icon_name(
            "channel-secure-symbolic", GTK_ICON_SIZE_MENU);
        gtk_box_pack_start(GTK_BOX(content), lock, FALSE, FALSE, 0);
    }
    const std::string strength_text = std::to_string(net.strength) + "%";
    GtkWidget *strength_label = gtk_label_new(strength_text.c_str());
    gtk_label_set_width_chars(GTK_LABEL(strength_label), 4);
    gtk_label_set_xalign(GTK_LABEL(strength_label), 1.0f);
    gtk_style_context_add_class(gtk_widget_get_style_context(strength_label),
                                "dim-label");
    gtk_box_pack_start(GTK_BOX(content), strength_label, FALSE, FALSE, 0);
    if (net.connected) {
        GtkWidget *check = gtk_image_new_from_icon_name(
            "object-select-symbolic", GTK_ICON_SIZE_MENU);
        gtk_box_pack_start(GTK_BOX(content), check, FALSE, FALSE, 0);
    }
    gtk_container_add(GTK_CONTAINER(button), content);
    gtk_widget_set_sensitive(button, !self->wifi_pending.active);
    WifiAction *action = wifi_action(button, self, net.ssid);
    g_signal_connect(button, "clicked", G_CALLBACK(on_network_clicked), action);
    gtk_box_pack_start(GTK_BOX(row), button, TRUE, TRUE, 0);

    if (net.connected) {
        GtkWidget *disconnect = gtk_button_new_from_icon_name(
            "network-wireless-offline-symbolic", GTK_ICON_SIZE_MENU);
        gtk_button_set_relief(GTK_BUTTON(disconnect), GTK_RELIEF_NONE);
        gtk_widget_set_tooltip_text(disconnect, "Disconnect");
        gtk_widget_set_sensitive(disconnect, !self->wifi_pending.active);
        WifiAction *a = wifi_action(disconnect, self, net.ssid);
        g_signal_connect(disconnect, "clicked", G_CALLBACK(on_disconnect_clicked), a);
        gtk_box_pack_start(GTK_BOX(row), disconnect, FALSE, FALSE, 0);
    }
    if (net.saved) {
        GtkWidget *forget = gtk_button_new_from_icon_name(
            "user-trash-symbolic", GTK_ICON_SIZE_MENU);
        gtk_button_set_relief(GTK_BUTTON(forget), GTK_RELIEF_NONE);
        gtk_widget_set_tooltip_text(forget, "Forget");
        gtk_widget_set_sensitive(forget, !self->wifi_pending.active);
        WifiAction *a = wifi_action(forget, self, net.ssid);
        g_signal_connect(forget, "clicked", G_CALLBACK(on_forget_clicked), a);
        gtk_box_pack_start(GTK_BOX(row), forget, FALSE, FALSE, 0);
    }
    gtk_widget_show_all(row);
    return row;
}

void rebuild_wifi_list(ThinTail *self)
{
    GList *children = gtk_container_get_children(GTK_CONTAINER(self->wifi_list));
    for (GList *item = children; item != nullptr; item = item->next)
        gtk_widget_destroy(GTK_WIDGET(item->data));
    g_list_free(children);
    for (const WifiNetwork &net : self->wifi_networks)
        gtk_box_pack_start(GTK_BOX(self->wifi_list),
                           create_network_row(self, net), FALSE, FALSE, 0);
}

void update_wifi_ui(ThinTail *self)
{
    if (self->wifi_section == nullptr || self->nm_client == nullptr) {
        if (self->wifi_section != nullptr)
            gtk_widget_set_visible(self->wifi_section, FALSE);
        if (self->wifi_panel_icon != nullptr)
            gtk_widget_set_visible(self->wifi_panel_icon, FALSE);
        self->network_tooltip.clear();
        update_panel_tooltip(self);
        return;
    }

    const bool hw_enabled =
        nm_client_wireless_hardware_get_enabled(self->nm_client) != FALSE;
    const bool enabled = nm_client_wireless_get_enabled(self->nm_client) != FALSE;

    bool has_wifi = false;
    bool wired_visible = false;
    std::string wired_text;
    std::string active_ssid;
    uint8_t active_strength = 0;
    bool active_connected = false;

    const GPtrArray *devices = nm_client_get_devices(self->nm_client);
    if (devices != nullptr) {
        for (guint i = 0; i < devices->len; ++i) {
            NMDevice *dev = NM_DEVICE(g_ptr_array_index(devices, i));
            if (!has_wifi && NM_IS_DEVICE_WIFI(dev)) {
                has_wifi = true;
                auto *wifi = NM_DEVICE_WIFI(dev);
                NMAccessPoint *active_ap =
                    nm_device_wifi_get_active_access_point(wifi);
                if (active_ap != nullptr
                    && nm_device_get_state(dev) == NM_DEVICE_STATE_ACTIVATED) {
                    active_connected = true;
                    active_ssid = wifi_display_ssid(ap_ssid(active_ap));
                    active_strength = nm_access_point_get_strength(active_ap);
                }
            }
            if (!wired_visible && NM_IS_DEVICE_ETHERNET(dev)) {
                const bool carrier =
                    nm_device_ethernet_get_carrier(NM_DEVICE_ETHERNET(dev)) != FALSE;
                const NMDeviceState state = nm_device_get_state(dev);
                if (carrier || state == NM_DEVICE_STATE_ACTIVATED) {
                    wired_visible = true;
                    if (state == NM_DEVICE_STATE_ACTIVATED) {
                        wired_text = "Wired connected";
                    } else if (state == NM_DEVICE_STATE_PREPARE
                               || state == NM_DEVICE_STATE_CONFIG
                               || state == NM_DEVICE_STATE_NEED_AUTH
                               || state == NM_DEVICE_STATE_IP_CONFIG
                               || state == NM_DEVICE_STATE_IP_CHECK
                               || state == NM_DEVICE_STATE_SECONDARIES
                               || state == NM_DEVICE_STATE_DEACTIVATING) {
                        wired_text = "Wired connecting…";
                    } else {
                        wired_text = "Wired not connected";
                    }
                }
            }
        }
    }

    if (active_connected)
        self->network_tooltip = "Wi-Fi: " + active_ssid;
    else if (wired_visible && wired_text == "Wired connected")
        self->network_tooltip = "Wired";
    else
        self->network_tooltip = "Network: not connected";
    update_panel_tooltip(self);

    collect_wifi_networks(self);

    const bool wifi_on = has_wifi && hw_enabled && enabled;
    if (!wifi_on)
        self->wifi_list_expanded = false;
    const bool show_section = has_wifi || wired_visible;
    gtk_widget_set_visible(self->wifi_section, show_section);

    if (self->wifi_panel_icon != nullptr) {
        gtk_widget_set_visible(self->wifi_panel_icon, has_wifi);
        if (has_wifi) {
            const char *icon = "network-wireless-offline-symbolic";
            if (!hw_enabled)
                icon = "network-wireless-hardware-disabled-symbolic";
            else if (!enabled)
                icon = "network-wireless-disabled-symbolic";
            else if (self->wifi_pending.active)
                icon = "network-wireless-acquiring-symbolic";
            else if (active_connected)
                icon = wifi_signal_icon(active_strength);
            gtk_image_set_from_icon_name(GTK_IMAGE(self->wifi_panel_icon), icon,
                                         GTK_ICON_SIZE_BUTTON);
        }
    }

    if (has_wifi) {
        gtk_widget_set_visible(self->wifi_linked, TRUE);
        std::string label;
        if (!hw_enabled)
            label = "Wi-Fi unavailable";
        else if (!enabled)
            label = "Wi-Fi off";
        else if (self->wifi_pending.active)
            label = "Connecting…";
        else if (active_connected)
            label = active_ssid;
        else
            label = "Not connected";
        gtk_button_set_label(GTK_BUTTON(self->wifi_button), label.c_str());
        GtkStyleContext *button_context =
            gtk_widget_get_style_context(self->wifi_button);
        gtk_style_context_remove_class(button_context, "suggested-action");
        if (wifi_on)
            gtk_style_context_add_class(button_context, "suggested-action");
        gtk_widget_set_sensitive(self->wifi_button, hw_enabled);

        self->wifi_syncing = true;
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(self->wifi_arrow),
                                     self->wifi_list_expanded && wifi_on);
        gtk_widget_set_sensitive(self->wifi_arrow, wifi_on);
        GtkWidget *arrow_image = gtk_button_get_image(GTK_BUTTON(self->wifi_arrow));
        if (arrow_image != nullptr) {
            gtk_image_set_from_icon_name(
                GTK_IMAGE(arrow_image),
                self->wifi_list_expanded ? "pan-up-symbolic" : "pan-down-symbolic",
                GTK_ICON_SIZE_BUTTON);
        }
        gtk_widget_set_tooltip_text(
            self->wifi_arrow,
            self->wifi_list_expanded ? "Hide networks" : "Show networks");
        self->wifi_syncing = false;
    } else {
        gtk_widget_set_visible(self->wifi_linked, FALSE);
    }

    if (wifi_on && self->wifi_list_expanded && !self->wifi_networks.empty()) {
        rebuild_wifi_list(self);
        if (!gtk_widget_get_visible(self->wifi_list_scroll))
            gtk_widget_show_all(self->wifi_list_scroll);
    } else {
        gtk_widget_hide(self->wifi_list_scroll);
    }

    const bool show_password = wifi_on && self->wifi_list_expanded
        && self->password_prompt && !self->password_ssid.empty();
    if (show_password) {
        const std::string prompt =
            "Password for " + wifi_display_ssid(self->password_ssid);
        gtk_label_set_text(GTK_LABEL(self->password_label), prompt.c_str());
        gtk_label_set_text(GTK_LABEL(self->password_error_label),
                           self->password_error.c_str());
        if (!gtk_widget_get_visible(self->password_box))
            gtk_widget_show_all(self->password_box);
        gtk_widget_set_visible(self->password_error_label,
                               !self->password_error.empty());
        gtk_widget_set_sensitive(self->password_entry,
                                 !self->wifi_pending.active);
        gtk_widget_set_sensitive(self->password_button,
                                 !self->wifi_pending.active);
    } else {
        gtk_widget_hide(self->password_box);
    }

    if (wired_visible) {
        gtk_label_set_text(GTK_LABEL(self->wired_label), wired_text.c_str());
        if (!gtk_widget_get_visible(self->wired_row))
            gtk_widget_show_all(self->wired_row);
    } else {
        gtk_widget_hide(self->wired_row);
    }

    if (!self->wifi_error.empty() && wifi_on && self->wifi_list_expanded) {
        gtk_label_set_text(GTK_LABEL(self->wifi_error_label),
                           self->wifi_error.c_str());
        if (!gtk_widget_get_visible(self->wifi_error_label))
            gtk_widget_show(self->wifi_error_label);
    } else {
        gtk_widget_hide(self->wifi_error_label);
    }

    position_popup(self);
}

GtkWidget *create_wifi_controls(ThinTail *self)
{
    self->wifi_section = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_no_show_all(self->wifi_section, TRUE);
    gtk_widget_set_visible(self->wifi_section, FALSE);

    self->wifi_linked = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_style_context_add_class(gtk_widget_get_style_context(self->wifi_linked),
                                "linked");
    self->wifi_button = gtk_button_new_with_label("Wi-Fi off");
    gtk_widget_set_hexpand(self->wifi_button, TRUE);
    if (GtkWidget *label = gtk_bin_get_child(GTK_BIN(self->wifi_button))) {
        if (GTK_IS_LABEL(label)) {
            gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
            gtk_label_set_max_width_chars(GTK_LABEL(label), 20);
        }
    }
    g_signal_connect(self->wifi_button, "clicked",
                     G_CALLBACK(on_wifi_button_clicked), self);

    self->wifi_arrow = gtk_toggle_button_new();
    gtk_button_set_image(
        GTK_BUTTON(self->wifi_arrow),
        gtk_image_new_from_icon_name("pan-down-symbolic", GTK_ICON_SIZE_BUTTON));
    gtk_widget_set_tooltip_text(self->wifi_arrow, "Show networks");
    g_signal_connect(self->wifi_arrow, "toggled",
                     G_CALLBACK(on_wifi_arrow_toggled), self);

    gtk_box_pack_start(GTK_BOX(self->wifi_linked), self->wifi_button,
                       TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(self->wifi_linked), self->wifi_arrow,
                       FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(self->wifi_section), self->wifi_linked,
                       FALSE, FALSE, 0);
    gtk_widget_show_all(self->wifi_linked);

    self->wired_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget *wired_icon = gtk_image_new_from_icon_name(
        "network-wired-symbolic", GTK_ICON_SIZE_BUTTON);
    self->wired_label = gtk_label_new("Wired connected");
    gtk_label_set_xalign(GTK_LABEL(self->wired_label), 0.0f);
    gtk_box_pack_start(GTK_BOX(self->wired_row), wired_icon, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(self->wired_row), self->wired_label,
                       TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(self->wifi_section), self->wired_row,
                       FALSE, FALSE, 0);

    self->wifi_list_scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(self->wifi_list_scroll),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(
        GTK_SCROLLED_WINDOW(self->wifi_list_scroll), TRUE);
    gtk_scrolled_window_set_propagate_natural_width(
        GTK_SCROLLED_WINDOW(self->wifi_list_scroll), FALSE);
    gtk_scrolled_window_set_max_content_width(
        GTK_SCROLLED_WINDOW(self->wifi_list_scroll), 236);
    gtk_scrolled_window_set_max_content_height(
        GTK_SCROLLED_WINDOW(self->wifi_list_scroll), 180);
    self->wifi_list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_container_add(GTK_CONTAINER(self->wifi_list_scroll), self->wifi_list);
    gtk_box_pack_start(GTK_BOX(self->wifi_section), self->wifi_list_scroll,
                       FALSE, FALSE, 0);

    self->password_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    self->password_label = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(self->password_label), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(self->password_label), PANGO_ELLIPSIZE_END);
    GtkWidget *password_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    self->password_entry = gtk_entry_new();
    gtk_entry_set_visibility(GTK_ENTRY(self->password_entry), FALSE);
    gtk_entry_set_placeholder_text(GTK_ENTRY(self->password_entry), "Password");
    gtk_entry_set_input_purpose(GTK_ENTRY(self->password_entry),
                                GTK_INPUT_PURPOSE_PASSWORD);
    gtk_widget_set_hexpand(self->password_entry, TRUE);
    self->password_button = gtk_button_new_with_label("Connect");
    g_signal_connect(self->password_entry, "activate",
                     G_CALLBACK(on_password_activate), self);
    g_signal_connect(self->password_button, "clicked",
                     G_CALLBACK(on_password_clicked), self);
    gtk_box_pack_start(GTK_BOX(password_row), self->password_entry,
                       TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(password_row), self->password_button,
                       FALSE, FALSE, 0);
    self->password_error_label = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(self->password_error_label), 0.0f);
    gtk_style_context_add_class(
        gtk_widget_get_style_context(self->password_error_label), "error");
    gtk_box_pack_start(GTK_BOX(self->password_box), self->password_label,
                       FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(self->password_box), password_row,
                       FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(self->password_box), self->password_error_label,
                       FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(self->wifi_section), self->password_box,
                       FALSE, FALSE, 0);

    self->wifi_error_label = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(self->wifi_error_label), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(self->wifi_error_label), PANGO_ELLIPSIZE_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(self->wifi_error_label),
                                "dim-label");
    gtk_box_pack_start(GTK_BOX(self->wifi_section), self->wifi_error_label,
                       FALSE, FALSE, 0);
    return self->wifi_section;
}

void on_nm_client_changed(GObject *, GParamSpec *, gpointer owner)
{
    ThinTail *self = wifi_self_from_owner(owner);
    if (self == nullptr)
        return;
    poll_pending_state(self);
    update_wifi_ui(self);
}

void on_nm_device_changed(GObject *, GParamSpec *, gpointer owner)
{
    ThinTail *self = wifi_self_from_owner(owner);
    if (self == nullptr)
        return;
    poll_pending_state(self);
    update_wifi_ui(self);
}

void bind_nm_devices(ThinTail *self)
{
    if (self->nm_client == nullptr || self->popup == nullptr)
        return;
    const GPtrArray *devices = nm_client_get_devices(self->nm_client);
    if (devices == nullptr)
        return;
    for (guint i = 0; i < devices->len; ++i) {
        NMDevice *dev = NM_DEVICE(g_ptr_array_index(devices, i));
        if (g_object_get_data(G_OBJECT(dev), "thintail-nm-bound") != nullptr)
            continue;
        gboolean interesting = FALSE;
        if (NM_IS_DEVICE_WIFI(dev)) {
            interesting = TRUE;
            g_signal_connect_object(dev, "notify::access-points",
                                    G_CALLBACK(on_nm_device_changed),
                                    self->popup, G_CONNECT_DEFAULT);
            g_signal_connect_object(dev, "notify::active-access-point",
                                    G_CALLBACK(on_nm_device_changed),
                                    self->popup, G_CONNECT_DEFAULT);
            g_signal_connect_object(dev, "notify::state",
                                    G_CALLBACK(on_nm_device_changed),
                                    self->popup, G_CONNECT_DEFAULT);
        }
        if (NM_IS_DEVICE_ETHERNET(dev)) {
            interesting = TRUE;
            g_signal_connect_object(dev, "notify::carrier",
                                    G_CALLBACK(on_nm_device_changed),
                                    self->popup, G_CONNECT_DEFAULT);
            g_signal_connect_object(dev, "notify::state",
                                    G_CALLBACK(on_nm_device_changed),
                                    self->popup, G_CONNECT_DEFAULT);
        }
        if (interesting)
            g_object_set_data(G_OBJECT(dev), "thintail-nm-bound",
                              GINT_TO_POINTER(1));
    }
}

void on_nm_devices_changed(GObject *, GParamSpec *, gpointer owner)
{
    ThinTail *self = wifi_self_from_owner(owner);
    if (self == nullptr)
        return;
    bind_nm_devices(self);
    poll_pending_state(self);
    update_wifi_ui(self);
}

void on_nm_client_ready(GObject *, GAsyncResult *result, gpointer user_data)
{
    auto *request = static_cast<AsyncRequest *>(user_data);
    ThinTail *self = request->self;
    if (self != nullptr && self->nm_request == request)
        self->nm_request = nullptr;
    delete request;

    GError *error = nullptr;
    NMClient *client = nm_client_new_finish(result, &error);
    if (error != nullptr)
        g_error_free(error);

    if (self == nullptr) {
        if (client != nullptr)
            g_object_unref(client);
        return;
    }
    if (client == nullptr) {
        update_wifi_ui(self);
        return;
    }

    self->nm_client = client;
    g_signal_connect_object(client, "notify::wireless-enabled",
                            G_CALLBACK(on_nm_client_changed),
                            self->popup, G_CONNECT_DEFAULT);
    g_signal_connect_object(client, "notify::wireless-hardware-enabled",
                            G_CALLBACK(on_nm_client_changed),
                            self->popup, G_CONNECT_DEFAULT);
    g_signal_connect_object(client, "notify::active-connections",
                            G_CALLBACK(on_nm_client_changed),
                            self->popup, G_CONNECT_DEFAULT);
    g_signal_connect_object(client, "notify::connections",
                            G_CALLBACK(on_nm_client_changed),
                            self->popup, G_CONNECT_DEFAULT);
    g_signal_connect_object(client, "notify::devices",
                            G_CALLBACK(on_nm_devices_changed),
                            self->popup, G_CONNECT_DEFAULT);
    g_signal_connect_object(client, "notify::nm-running",
                            G_CALLBACK(on_nm_client_changed),
                            self->popup, G_CONNECT_DEFAULT);
    bind_nm_devices(self);
    update_wifi_ui(self);
}

void connect_wifi(ThinTail *self)
{
    if (self->nm_request != nullptr)
        return;
    self->nm_request = new AsyncRequest{self};
    nm_client_new_async(nullptr, on_nm_client_ready, self->nm_request);
}

void request_wifi_scan(ThinTail *self)
{
    if (self->nm_client == nullptr
        || !nm_client_wireless_get_enabled(self->nm_client)
        || !nm_client_wireless_hardware_get_enabled(self->nm_client)) {
        return;
    }
    const GPtrArray *devices = nm_client_get_devices(self->nm_client);
    if (devices == nullptr)
        return;
    for (guint i = 0; i < devices->len; ++i) {
        NMDevice *dev = NM_DEVICE(g_ptr_array_index(devices, i));
        if (!NM_IS_DEVICE_WIFI(dev))
            continue;
        auto *req = new NmAsync{};
        req->self = self;
        req->kind = NmAsyncKind::Scan;
        req->object = G_OBJECT(g_object_ref(dev));
        self->nm_async.push_back(req);
        nm_device_wifi_request_scan_async(NM_DEVICE_WIFI(dev), nullptr,
                                          on_scan_done, req);
    }
}

void cleanup_wifi(ThinTail *self)
{
    for (NmAsync *req : self->nm_async)
        req->self = nullptr;
    self->nm_async.clear();
    clear_wifi_pending(self);
    if (self->nm_request != nullptr) {
        self->nm_request->self = nullptr;
        self->nm_request = nullptr;
    }
    if (self->nm_client != nullptr) {
        if (self->popup != nullptr) {
            const GPtrArray *devices = nm_client_get_devices(self->nm_client);
            if (devices != nullptr) {
                for (guint i = 0; i < devices->len; ++i) {
                    g_signal_handlers_disconnect_by_data(
                        g_ptr_array_index(devices, i), self->popup);
                }
            }
            g_signal_handlers_disconnect_by_data(self->nm_client, self->popup);
        }
        g_object_unref(self->nm_client);
        self->nm_client = nullptr;
    }
}

void install_popup_css()
{
    static bool installed = false;
    if (installed)
        return;
    installed = true;
    GtkCssProvider *provider = gtk_css_provider_new();
    gtk_css_provider_load_from_data(
        provider,
        "window.thintail-popup { background-color: @theme_bg_color; border-radius: 12px; }\n"
        "window.thintail-popup.classic { border-radius: 6px; }\n"
        "window.thintail-popup.composited { background-color: transparent; }\n"
        ".thintail-popup-box { background-color: @theme_bg_color; border: 1px solid #000000; border-radius: 12px; padding: 12px; }\n"
        ".thintail-popup-box.classic { border-radius: 6px; }\n",
        -1, nullptr);
    gtk_style_context_add_provider_for_screen(
        gdk_screen_get_default(), GTK_STYLE_PROVIDER(provider),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);
}

void prepare_popup_visual(GtkWidget *popup)
{
    GdkScreen *screen = gtk_widget_get_screen(popup);
    if (screen == nullptr || !gdk_screen_is_composited(screen))
        return;
    GdkVisual *visual = gdk_screen_get_rgba_visual(screen);
    if (visual == nullptr)
        return;
    gtk_widget_set_visual(popup, visual);
    gtk_widget_set_app_paintable(popup, TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(popup), "composited");
}

void load_settings(ThinTail *self)
{
    gchar *path = xfce_panel_plugin_save_location(self->plugin, FALSE);
    if (path == nullptr)
        return;
    GKeyFile *file = g_key_file_new();
    if (g_key_file_load_from_file(file, path, G_KEY_FILE_NONE, nullptr)) {
        GError *error = nullptr;
        const gboolean show = g_key_file_get_boolean(
            file, "Settings", "ShowBatteryPercentage", &error);
        if (error == nullptr)
            self->show_battery_percentage = show;
        else
            g_error_free(error);
        error = nullptr;
        gchar *style = g_key_file_get_string(file, "Settings", "PopupStyle", &error);
        if (error == nullptr && style != nullptr)
            self->classic_style = g_strcmp0(style, "floating") != 0;
        else if (error != nullptr)
            g_error_free(error);
        g_free(style);
    }
    g_key_file_free(file);
    g_free(path);
}

void save_settings(ThinTail *self)
{
    gchar *path = xfce_panel_plugin_save_location(self->plugin, TRUE);
    if (path == nullptr)
        return;
    GKeyFile *file = g_key_file_new();
    g_key_file_load_from_file(file, path, G_KEY_FILE_KEEP_COMMENTS, nullptr);
    g_key_file_set_boolean(file, "Settings", "ShowBatteryPercentage",
                           self->show_battery_percentage);
    g_key_file_set_string(file, "Settings", "PopupStyle",
                          self->classic_style ? "classic" : "floating");
    GError *error = nullptr;
    if (!g_key_file_save_to_file(file, path, &error) && error != nullptr)
        g_error_free(error);
    g_key_file_free(file);
    g_free(path);
}

void apply_popup_style(ThinTail *self)
{
    if (self->popup == nullptr || self->popup_box == nullptr)
        return;
    GtkStyleContext *popup_context = gtk_widget_get_style_context(self->popup);
    GtkStyleContext *box_context = gtk_widget_get_style_context(self->popup_box);
    if (self->classic_style) {
        gtk_style_context_add_class(popup_context, "classic");
        gtk_style_context_add_class(box_context, "classic");
    } else {
        gtk_style_context_remove_class(popup_context, "classic");
        gtk_style_context_remove_class(box_context, "classic");
    }
    gtk_widget_queue_draw(self->popup);
    position_popup(self);
}

void on_show_battery_percentage_toggled(GtkToggleButton *button, gpointer user_data)
{
    auto *self = static_cast<ThinTail *>(user_data);
    self->show_battery_percentage = gtk_toggle_button_get_active(button);
    save_settings(self);
    update_battery_from_proxy(self);
}

void on_popup_style_toggled(GtkToggleButton *button, gpointer user_data)
{
    if (!gtk_toggle_button_get_active(button))
        return;
    auto *self = static_cast<ThinTail *>(user_data);
    const bool classic =
        GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "classic-style")) != 0;
    if (self->classic_style == classic)
        return;
    self->classic_style = classic;
    apply_popup_style(self);
    save_settings(self);
}

void on_properties_response(GtkDialog *dialog, gint, gpointer)
{
    gtk_widget_destroy(GTK_WIDGET(dialog));
}

void on_properties_destroy(GtkWidget *, gpointer user_data)
{
    auto *self = static_cast<ThinTail *>(user_data);
    self->properties_dialog = nullptr;
    xfce_panel_plugin_unblock_menu(self->plugin);
}

void show_properties(ThinTail *self)
{
    if (self->properties_dialog != nullptr) {
        gtk_window_present(GTK_WINDOW(self->properties_dialog));
        return;
    }

    xfce_panel_plugin_block_menu(self->plugin);
    GtkWidget *toplevel = gtk_widget_get_toplevel(self->button);
    GtkWindow *parent = GTK_IS_WINDOW(toplevel) ? GTK_WINDOW(toplevel) : nullptr;
    GtkWidget *dialog = gtk_dialog_new_with_buttons(
        "ThinTail Properties", parent, GTK_DIALOG_DESTROY_WITH_PARENT,
        "Close", GTK_RESPONSE_CLOSE, nullptr);
    gtk_window_set_icon_name(GTK_WINDOW(dialog), "thintail");

    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
    gtk_container_set_border_width(GTK_CONTAINER(box), 12);

    GtkWidget *battery_check =
        gtk_check_button_new_with_label("Show battery percentage on panel");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(battery_check),
                                 self->show_battery_percentage);
    g_signal_connect(battery_check, "toggled",
                     G_CALLBACK(on_show_battery_percentage_toggled), self);
    gtk_box_pack_start(GTK_BOX(box), battery_check, FALSE, FALSE, 0);

    GtkWidget *style_label = gtk_label_new("Popup style");
    gtk_label_set_xalign(GTK_LABEL(style_label), 0.0f);
    GtkWidget *classic = gtk_radio_button_new_with_label(nullptr, "Classic");
    GtkWidget *floating = gtk_radio_button_new_with_label_from_widget(
        GTK_RADIO_BUTTON(classic), "Floating");
    g_object_set_data(G_OBJECT(classic), "classic-style", GINT_TO_POINTER(1));
    g_object_set_data(G_OBJECT(floating), "classic-style", GINT_TO_POINTER(0));
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(
        self->classic_style ? classic : floating), TRUE);
    g_signal_connect(classic, "toggled", G_CALLBACK(on_popup_style_toggled), self);
    g_signal_connect(floating, "toggled", G_CALLBACK(on_popup_style_toggled), self);
    gtk_box_pack_start(GTK_BOX(box), style_label, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), classic, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), floating, FALSE, FALSE, 0);

    gtk_container_add(GTK_CONTAINER(content), box);
    g_signal_connect(dialog, "response", G_CALLBACK(on_properties_response), nullptr);
    g_signal_connect(dialog, "destroy", G_CALLBACK(on_properties_destroy), self);
    self->properties_dialog = dialog;
    gtk_widget_show_all(dialog);
}

void on_configure_plugin(XfcePanelPlugin *, gpointer user_data)
{
    show_properties(static_cast<ThinTail *>(user_data));
}

GtkWidget *create_popup(ThinTail *self)
{
    install_popup_css();
    GtkWidget *popup = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_style_context_add_class(gtk_widget_get_style_context(popup),
                                "thintail-popup");
    prepare_popup_visual(popup);
    gtk_window_set_title(GTK_WINDOW(popup), "ThinTail");
    gtk_window_set_icon_name(GTK_WINDOW(popup), "thintail");
    gtk_window_set_decorated(GTK_WINDOW(popup), FALSE);
    gtk_window_set_resizable(GTK_WINDOW(popup), FALSE);
    gtk_window_set_skip_taskbar_hint(GTK_WINDOW(popup), TRUE);
    gtk_window_set_skip_pager_hint(GTK_WINDOW(popup), TRUE);
    gtk_window_set_type_hint(GTK_WINDOW(popup), GDK_WINDOW_TYPE_HINT_POPUP_MENU);
    gtk_window_set_accept_focus(GTK_WINDOW(popup), TRUE);
    gtk_window_set_focus_on_map(GTK_WINDOW(popup), TRUE);
    gtk_window_set_destroy_with_parent(GTK_WINDOW(popup), TRUE);
    g_object_set_data(G_OBJECT(popup), "thintail-self", self);
    gtk_widget_set_can_focus(popup, TRUE);
    gtk_widget_add_events(popup, GDK_BUTTON_PRESS_MASK | GDK_KEY_PRESS_MASK);

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    self->popup_box = box;
    gtk_style_context_add_class(gtk_widget_get_style_context(box),
                                "thintail-popup-box");
    gtk_widget_set_size_request(box, 260, -1);
    gtk_box_pack_start(GTK_BOX(box), create_battery_button(self), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), create_volume_controls(self), FALSE, FALSE, 0);
    self->brightness_row = create_brightness_controls(self);
    gtk_box_pack_start(GTK_BOX(box), self->brightness_row, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), create_wifi_controls(self), FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(popup), box);

    g_signal_connect(popup, "key-press-event", G_CALLBACK(on_popup_key_press), self);
    g_signal_connect(popup, "button-press-event", G_CALLBACK(on_popup_button_press), self);
    g_signal_connect(popup, "map-event", G_CALLBACK(on_popup_map_event), self);
    return popup;
}

void destroy_plugin(gpointer data)
{
    auto *self = static_cast<ThinTail *>(data);
    release_grab(self);
    disconnect_media_keys();
    if (self->reconnect_id != 0) {
        g_source_remove(self->reconnect_id);
        self->reconnect_id = 0;
    }
    if (self->bus_request != nullptr) {
        self->bus_request->self = nullptr;
        self->bus_request = nullptr;
    }
    if (self->session_bus_request != nullptr) {
        self->session_bus_request->self = nullptr;
        self->session_bus_request = nullptr;
    }
    if (self->notify_request != nullptr) {
        self->notify_request->self = nullptr;
        self->notify_request = nullptr;
    }
    if (self->session_bus != nullptr) {
        g_object_unref(self->session_bus);
        self->session_bus = nullptr;
    }
    if (self->battery_request != nullptr) {
        self->battery_request->self = nullptr;
        self->battery_request = nullptr;
    }
    if (self->battery_proxy != nullptr) {
        if (self->battery_changed_id != 0)
            g_signal_handler_disconnect(self->battery_proxy, self->battery_changed_id);
        g_object_unref(self->battery_proxy);
        self->battery_proxy = nullptr;
    }
    if (self->system_bus != nullptr) {
        g_object_unref(self->system_bus);
        self->system_bus = nullptr;
    }
    cleanup_wifi(self);
    if (self->uevent_watch_id != 0) {
        g_source_remove(self->uevent_watch_id);
        self->uevent_watch_id = 0;
    }
    if (self->uevent_fd >= 0) {
        close(self->uevent_fd);
        self->uevent_fd = -1;
    }
    teardown_audio(self);
    if (self->properties_dialog != nullptr)
        gtk_widget_destroy(self->properties_dialog);
    if (self->popup != nullptr)
        gtk_widget_destroy(self->popup);
    delete self;
}

void thintail_construct(XfcePanelPlugin *plugin);

void thintail_realize(XfcePanelPlugin *plugin)
{
    if (g_object_get_data(G_OBJECT(plugin), "thintail") == nullptr)
        thintail_construct(plugin);
}

void thintail_construct(XfcePanelPlugin *plugin)
{
    auto *self = new ThinTail{};
    self->plugin = plugin;
    g_object_set_data_full(G_OBJECT(plugin), "thintail", self, destroy_plugin);

    load_settings(self);

    const gint icon_size = panel_icon_size(plugin);
    self->wifi_panel_icon = gtk_image_new_from_icon_name(
        "network-wireless-offline-symbolic", GTK_ICON_SIZE_BUTTON);
    self->mic_panel_icon = gtk_image_new_from_icon_name(
        "audio-input-microphone-symbolic", GTK_ICON_SIZE_BUTTON);
    self->volume_panel_icon = gtk_image_new_from_icon_name(
        "audio-volume-muted-symbolic", GTK_ICON_SIZE_BUTTON);
    self->battery_panel_icon = gtk_image_new_from_icon_name(
        "battery-level-100-symbolic", GTK_ICON_SIZE_BUTTON);
    self->battery_panel_label = gtk_label_new("");
    gtk_image_set_pixel_size(GTK_IMAGE(self->wifi_panel_icon), icon_size);
    gtk_image_set_pixel_size(GTK_IMAGE(self->mic_panel_icon), icon_size);
    gtk_image_set_pixel_size(GTK_IMAGE(self->volume_panel_icon), icon_size);
    gtk_image_set_pixel_size(GTK_IMAGE(self->battery_panel_icon), icon_size);
    gtk_widget_set_no_show_all(self->wifi_panel_icon, TRUE);
    gtk_widget_set_visible(self->wifi_panel_icon, FALSE);
    gtk_widget_set_no_show_all(self->mic_panel_icon, TRUE);
    gtk_widget_set_visible(self->mic_panel_icon, FALSE);
    gtk_widget_set_no_show_all(self->battery_panel_icon, TRUE);
    gtk_widget_set_visible(self->battery_panel_icon, FALSE);
    gtk_widget_set_no_show_all(self->battery_panel_label, TRUE);
    gtk_widget_set_visible(self->battery_panel_label, FALSE);
    gtk_widget_set_valign(self->wifi_panel_icon, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(self->mic_panel_icon, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(self->volume_panel_icon, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(self->battery_panel_icon, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(self->battery_panel_label, GTK_ALIGN_CENTER);

    self->panel_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_box_pack_start(GTK_BOX(self->panel_box), self->wifi_panel_icon,
                       FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(self->panel_box), self->mic_panel_icon,
                       FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(self->panel_box), self->volume_panel_icon,
                       FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(self->panel_box), self->battery_panel_icon,
                       FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(self->panel_box), self->battery_panel_label,
                       FALSE, FALSE, 0);

    self->button = xfce_panel_create_button();
    gtk_container_add(GTK_CONTAINER(self->button), self->panel_box);
    gtk_widget_set_tooltip_text(self->button, "ThinTail");
    gtk_widget_add_events(self->button, GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
    g_signal_connect(self->button, "clicked", G_CALLBACK(on_button_clicked), self);
    g_signal_connect(self->button, "scroll-event", G_CALLBACK(on_button_scroll), self);
    g_signal_connect(plugin, "size-changed", G_CALLBACK(on_size_changed), self);

    self->popup = create_popup(self);
    apply_popup_style(self);
    xfce_panel_plugin_menu_show_configure(plugin);
    g_signal_connect(plugin, "configure-plugin",
                     G_CALLBACK(on_configure_plugin), self);
    update_volume_controls(self);
    init_brightness(self);

    gtk_container_add(GTK_CONTAINER(plugin), self->button);
    gtk_widget_show_all(self->button);

    connect_audio(self);
    connect_system_bus(self);
    connect_session_bus(self);
    connect_wifi(self);
    connect_media_keys(self);
}

} // namespace

extern "C" {

G_MODULE_EXPORT XfcePanelPlugin *xfce_panel_module_construct(
    const gchar *name, gint unique_id, const gchar *display_name,
    const gchar *comment, gchar **arguments, GdkScreen *screen)
{
    if (!GDK_IS_SCREEN(screen) || name == nullptr || unique_id == -1)
        return nullptr;

    auto *plugin = XFCE_PANEL_PLUGIN(g_object_new(
        XFCE_TYPE_PANEL_PLUGIN,
        "name", name,
        "unique-id", unique_id,
        "display-name", display_name,
        "comment", comment,
        "arguments", arguments,
        nullptr));

    g_signal_connect_after(G_OBJECT(plugin), "realize",
                           G_CALLBACK(thintail_realize), nullptr);
    return plugin;
}

}
