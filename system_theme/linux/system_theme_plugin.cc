#include "include/system_theme/system_theme_plugin.h"
#include "accent_color.h"

#include <flutter_linux/flutter_linux.h>
#include <gio/gio.h>
#include <gtk/gtk.h>
#include <sys/utsname.h>

#include <cstring>

static constexpr char kPortalName[] = "org.freedesktop.portal.Desktop";
static constexpr char kPortalPath[] = "/org/freedesktop/portal/desktop";
static constexpr char kPortalSettingsInterface[] =
	"org.freedesktop.portal.Settings";
static constexpr char kXdgAppearanceNamespace[] = "org.freedesktop.appearance";
static constexpr char kGnomeDesktopInterfaceSchema[] =
	"org.gnome.desktop.interface";
static constexpr char kAccentColorKey[] = "accent-color";
static constexpr gint kPortalCallTimeoutMs = 2000;

#define SYSTEM_THEME_PLUGIN(obj) \
  (G_TYPE_CHECK_INSTANCE_CAST((obj), system_theme_plugin_get_type(), \
                              SystemThemePlugin))

enum PortalProxyState {
	kPortalProxyUninitialized = 0,
	kPortalProxyInitializing,
	kPortalProxyReady,
	kPortalProxyUnavailable,
};

struct _SystemThemePlugin {
	GObject parent_instance;
	FlPluginRegistrar *registrar;
	FlEventChannel *event_channel;
	GDBusProxy *portal_proxy;
	PortalProxyState portal_proxy_state;
	gulong portal_signal_handler_id;
	GCancellable *cancellable;
	gboolean disposed;
	gboolean portal_read_in_flight;
	gboolean portal_read_queued;
	gboolean portal_cache_initialized;
	guint64 portal_state_generation;
	SystemThemeColorState portal_color_cache;
	GSettings *gnome_settings;
	gboolean gnome_settings_initialized;
	gulong gnome_settings_handler_id;
	gboolean is_listening;
	GWeakRef observed_widget;
	gulong style_updated_handler_id;
	guint reconcile_idle_id;
	SystemThemeColorState delivered_color_state;
	GPtrArray *pending_method_calls;
};

struct PortalReadRequest {
	SystemThemePlugin *plugin;
	guint64 generation;
	bool tried_legacy_read;
};

struct PluginRefGuard {
	SystemThemePlugin *plugin;
	~PluginRefGuard() {
		if (plugin != nullptr) {
			g_object_unref(plugin);
		}
	}
};

G_DEFINE_TYPE(SystemThemePlugin, system_theme_plugin, g_object_get_type())

static void portal_read_request_free(PortalReadRequest *request) {
	if (request == nullptr) {
		return;
	}
	if (request->plugin != nullptr) {
		g_object_unref(request->plugin);
	}
	delete request;
}

static bool has_pending_method_calls(const SystemThemePlugin *self) {
	return self->pending_method_calls != nullptr &&
		   self->pending_method_calls->len > 0;
}

static bool ensure_gnome_settings(SystemThemePlugin *self) {
	if (!self->gnome_settings_initialized) {
		self->gnome_settings_initialized = TRUE;
		GSettingsSchemaSource *source = g_settings_schema_source_get_default();
		if (source != nullptr) {
			g_autoptr(GSettingsSchema) schema =
					g_settings_schema_source_lookup(
							source, kGnomeDesktopInterfaceSchema, TRUE);
			if (schema != nullptr &&
				g_settings_schema_has_key(schema, kAccentColorKey)) {
				self->gnome_settings =
						g_settings_new_full(schema, nullptr, nullptr);
			}
		}
	}
	return self->gnome_settings != nullptr;
}

static bool extract_portal_accent_color(GVariant *variant,
                                        SystemThemeColor *color) {
	if (variant == nullptr || color == nullptr) {
		return false;
	}

	g_autoptr(GVariant) current = g_variant_ref(variant);
	if (g_variant_is_of_type(current, G_VARIANT_TYPE("(v)"))) {
		GVariant *child = g_variant_get_child_value(current, 0);
		g_variant_unref(current);
		current = child;
	}

	while (g_variant_is_of_type(current, G_VARIANT_TYPE_VARIANT)) {
		GVariant *inner = g_variant_get_variant(current);
		g_variant_unref(current);
		current = inner;
	}

	if (!g_variant_is_of_type(current, G_VARIANT_TYPE("(ddd)"))) {
		return false;
	}

	double red = 0.0;
	double green = 0.0;
	double blue = 0.0;
	g_variant_get(current, "(ddd)", &red, &green, &blue);
	return system_theme_portal_rgb_to_color(red, green, blue, color);
}

static bool lookup_gnome_accent_color(SystemThemePlugin *self,
                                      SystemThemeColor *color) {
	if (!ensure_gnome_settings(self)) {
		return false;
	}

	g_autofree gchar *name =
			g_settings_get_string(self->gnome_settings, kAccentColorKey);
	return system_theme_gnome_accent_name_to_color(name, color);
}

static bool lookup_gtk_accent_color(SystemThemePlugin *self,
                                    SystemThemeColor *color) {
	if (self->registrar == nullptr || color == nullptr) {
		return false;
	}

	FlView *view = fl_plugin_registrar_get_view(self->registrar);
	if (view == nullptr) {
		return false;
	}

	GtkWidget *widget = GTK_WIDGET(view);
	GtkStyleContext *context = gtk_widget_get_style_context(widget);
	if (context == nullptr) {
		return false;
	}

	GdkRGBA accent_color = {};
	const bool found = gtk_style_context_lookup_color(
			context, "theme_selected_bg_color", &accent_color);
	return system_theme_rgba_to_color(
			found, accent_color.red, accent_color.green, accent_color.blue,
			accent_color.alpha, color);
}

static bool lookup_fallback_accent_color(SystemThemePlugin *self,
                                         SystemThemeColor *color) {
	return lookup_gnome_accent_color(self, color) ||
		   lookup_gtk_accent_color(self, color);
}

static bool resolve_current_accent_color(SystemThemePlugin *self,
                                         SystemThemeColor *color) {
	if (self->portal_color_cache.has_color) {
		return system_theme_resolve_accent_color(
				&self->portal_color_cache, false, {}, color);
	}

	SystemThemeColor fallback = {};
	const bool has_fallback = lookup_fallback_accent_color(self, &fallback);
	return system_theme_resolve_accent_color(
			&self->portal_color_cache, has_fallback, fallback, color);
}

static FlValue *color_to_fl_value_map(const SystemThemeColor &color) {
	FlValue *map = fl_value_new_map();
	fl_value_set_string_take(map, "R", fl_value_new_int(color.red));
	fl_value_set_string_take(map, "G", fl_value_new_int(color.green));
	fl_value_set_string_take(map, "B", fl_value_new_int(color.blue));
	fl_value_set_string_take(map, "A", fl_value_new_int(color.alpha));

	FlValue *colors = fl_value_new_map();
	fl_value_set_string_take(colors, "accent", map);
	return colors;
}

static void respond_to_method_call(SystemThemePlugin *self,
                                   FlMethodCall *method_call,
                                   bool found,
                                   const SystemThemeColor &color) {
	g_autoptr(FlMethodResponse) response = nullptr;
	if (!found) {
		response = FL_METHOD_RESPONSE(fl_method_success_response_new(nullptr));
	} else {
		g_autoptr(FlValue) colors = color_to_fl_value_map(color);
		response = FL_METHOD_RESPONSE(fl_method_success_response_new(colors));
	}

	g_autoptr(GError) error = nullptr;
	if (!fl_method_call_respond(method_call, response, &error)) {
		g_warning("Failed to send method call response: %s",
				  error != nullptr ? error->message : "unknown error");
		return;
	}

	if (found) {
		system_theme_color_state_update(
				&self->delivered_color_state, true, color);
	}
}

static void flush_pending_method_calls(SystemThemePlugin *self) {
	if (self->disposed || !has_pending_method_calls(self)) {
		return;
	}

	GPtrArray *calls = self->pending_method_calls;
	self->pending_method_calls = g_ptr_array_new_with_free_func(g_object_unref);

	SystemThemeColor color = {};
	const bool found = resolve_current_accent_color(self, &color);

	for (guint i = 0; i < calls->len; ++i) {
		FlMethodCall *method_call =
				static_cast<FlMethodCall *>(g_ptr_array_index(calls, i));
		respond_to_method_call(self, method_call, found, color);
	}

	g_ptr_array_unref(calls);
}

static void emit_color_if_changed(SystemThemePlugin *self,
                                  bool found,
                                  const SystemThemeColor &color) {
	if (self->disposed || !self->is_listening ||
		self->event_channel == nullptr) {
		return;
	}
	if (!system_theme_color_state_should_emit(
			&self->delivered_color_state, found, color)) {
		return;
	}

	g_autoptr(FlValue) colors = color_to_fl_value_map(color);
	g_autoptr(GError) error = nullptr;
	if (!fl_event_channel_send(self->event_channel, colors, nullptr, &error)) {
		g_warning("Failed to send system theme change event: %s",
				  error != nullptr ? error->message : "unknown error");
		return;
	}

	system_theme_color_state_update(&self->delivered_color_state, true, color);
}

static void emit_resolved_color_if_changed(SystemThemePlugin *self) {
	SystemThemeColor color = {};
	const bool found = resolve_current_accent_color(self, &color);
	emit_color_if_changed(self, found, color);
}

static void disconnect_signal_if_connected(gpointer instance,
                                           gulong *handler_id) {
	if (instance != nullptr && *handler_id != 0 &&
		g_signal_handler_is_connected(instance, *handler_id)) {
		g_signal_handler_disconnect(instance, *handler_id);
	}
	*handler_id = 0;
}

static void stop_listening(SystemThemePlugin *self) {
	self->is_listening = FALSE;

	if (self->reconcile_idle_id != 0) {
		g_source_remove(self->reconcile_idle_id);
		self->reconcile_idle_id = 0;
	}

	disconnect_signal_if_connected(self->portal_proxy,
								   &self->portal_signal_handler_id);
	disconnect_signal_if_connected(self->gnome_settings,
								   &self->gnome_settings_handler_id);

	g_autoptr(GObject) widget =
			static_cast<GObject *>(g_weak_ref_get(&self->observed_widget));
	disconnect_signal_if_connected(widget, &self->style_updated_handler_id);

	g_weak_ref_set(&self->observed_widget, nullptr);
}

static gboolean reconcile_idle_cb(gpointer user_data) {
	SystemThemePlugin *self = SYSTEM_THEME_PLUGIN(user_data);
	self->reconcile_idle_id = 0;
	if (!self->disposed && self->is_listening) {
		emit_resolved_color_if_changed(self);
	}
	return G_SOURCE_REMOVE;
}

static void schedule_reconcile_idle(SystemThemePlugin *self) {
	if (self->disposed || !self->is_listening || self->reconcile_idle_id != 0) {
		return;
	}
	self->reconcile_idle_id = g_idle_add_full(
			G_PRIORITY_DEFAULT_IDLE, reconcile_idle_cb, g_object_ref(self),
			g_object_unref);
}

static void portal_signal_cb(GDBusProxy *proxy,
                             const gchar *sender_name,
                             const gchar *signal_name,
                             GVariant *parameters,
                             gpointer user_data) {
	SystemThemePlugin *self = SYSTEM_THEME_PLUGIN(user_data);
	if (self->disposed || g_strcmp0(signal_name, "SettingChanged") != 0 ||
		parameters == nullptr ||
		!g_variant_is_of_type(parameters, G_VARIANT_TYPE("(ssv)"))) {
		return;
	}

	const gchar *ns = nullptr;
	const gchar *key = nullptr;
	g_autoptr(GVariant) value = nullptr;
	g_variant_get(parameters, "(&s&sv)", &ns, &key, &value);
	if (g_strcmp0(ns, kXdgAppearanceNamespace) != 0 ||
		g_strcmp0(key, kAccentColorKey) != 0) {
		return;
	}

	SystemThemeColor portal_color = {};
	const bool portal_found = extract_portal_accent_color(value, &portal_color);
	self->portal_state_generation++;
	system_theme_color_state_set(
			&self->portal_color_cache, portal_found, portal_color);
	self->portal_cache_initialized = TRUE;

	emit_resolved_color_if_changed(self);
}

static void connect_portal_signal_if_needed(SystemThemePlugin *self) {
	if (self->disposed || !self->is_listening ||
		self->portal_proxy == nullptr ||
		self->portal_signal_handler_id != 0) {
		return;
	}

	self->portal_signal_handler_id = g_signal_connect_object(
			self->portal_proxy, "g-signal",
			G_CALLBACK(portal_signal_cb), self,
			static_cast<GConnectFlags>(0));
}

static void start_portal_read_async(SystemThemePlugin *self);

static void portal_read_ready_cb(GObject *source_object,
                                 GAsyncResult *res,
                                 gpointer user_data);

static void call_portal_settings_method_async(GDBusProxy *proxy,
                                              const gchar *method_name,
                                              GCancellable *cancellable,
                                              PortalReadRequest *request) {
	g_dbus_proxy_call(
			proxy,
			method_name,
			g_variant_new("(ss)", kXdgAppearanceNamespace, kAccentColorKey),
			G_DBUS_CALL_FLAGS_NONE,
			kPortalCallTimeoutMs,
			cancellable,
			portal_read_ready_cb,
			request);
}

static void portal_read_ready_cb(GObject *source_object,
                                 GAsyncResult *res,
                                 gpointer user_data) {
	PortalReadRequest *request = static_cast<PortalReadRequest *>(user_data);
	SystemThemePlugin *self = request->plugin;

	g_autoptr(GError) error = nullptr;
	g_autoptr(GVariant) value = g_dbus_proxy_call_finish(
			G_DBUS_PROXY(source_object), res, &error);

	if (self->disposed ||
		g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
		portal_read_request_free(request);
		return;
	}

	if (value == nullptr && !request->tried_legacy_read &&
		g_error_matches(error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD)) {
		request->tried_legacy_read = true;
		call_portal_settings_method_async(
				G_DBUS_PROXY(source_object), "Read", self->cancellable,
				request);
		return;
	}

	self->portal_read_in_flight = FALSE;

	if (request->generation == self->portal_state_generation) {
		SystemThemeColor portal_color = {};
		const bool portal_found =
				value != nullptr &&
				extract_portal_accent_color(value, &portal_color);
		system_theme_color_state_set(
				&self->portal_color_cache, portal_found, portal_color);
		self->portal_cache_initialized = TRUE;
	}

	flush_pending_method_calls(self);

	if (self->is_listening) {
		emit_resolved_color_if_changed(self);
	}

	if (self->portal_read_queued) {
		self->portal_read_queued = FALSE;
		if (self->portal_proxy_state == kPortalProxyReady &&
			(self->is_listening || has_pending_method_calls(self))) {
			start_portal_read_async(self);
		}
	}

	portal_read_request_free(request);
}

static void start_portal_read_async(SystemThemePlugin *self) {
	if (self->disposed || self->portal_proxy == nullptr ||
		self->portal_read_in_flight) {
		return;
	}

	self->portal_read_in_flight = TRUE;
	PortalReadRequest *request = new PortalReadRequest{
			SYSTEM_THEME_PLUGIN(g_object_ref(self)),
			self->portal_state_generation,
			false,
	};
	call_portal_settings_method_async(
			self->portal_proxy, "ReadOne", self->cancellable, request);
}

static void portal_proxy_ready_cb(GObject *source_object,
                                  GAsyncResult *res,
                                  gpointer user_data) {
	PluginRefGuard self_guard{SYSTEM_THEME_PLUGIN(user_data)};
	SystemThemePlugin *self = self_guard.plugin;

	g_autoptr(GError) error = nullptr;
	GDBusProxy *proxy = g_dbus_proxy_new_for_bus_finish(res, &error);

	if (self->disposed ||
		g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
		if (proxy != nullptr) {
			g_object_unref(proxy);
		}
		return;
	}

	if (proxy != nullptr) {
		self->portal_proxy = proxy;
		self->portal_proxy_state = kPortalProxyReady;
		connect_portal_signal_if_needed(self);

		const bool should_read = self->portal_read_queued &&
								 (self->is_listening ||
								  has_pending_method_calls(self));
		self->portal_read_queued = FALSE;
		if (should_read) {
			start_portal_read_async(self);
		}
		return;
	}

	self->portal_proxy_state = kPortalProxyUnavailable;
	self->portal_read_queued = FALSE;
	system_theme_color_state_reset(&self->portal_color_cache);
	self->portal_cache_initialized = TRUE;

	flush_pending_method_calls(self);
	if (self->is_listening) {
		emit_resolved_color_if_changed(self);
	}
}

static void ensure_portal_proxy_async(SystemThemePlugin *self) {
	if (self->disposed ||
		self->portal_proxy_state != kPortalProxyUninitialized) {
		return;
	}

	self->portal_proxy_state = kPortalProxyInitializing;
	g_dbus_proxy_new_for_bus(
			G_BUS_TYPE_SESSION,
			G_DBUS_PROXY_FLAGS_DO_NOT_LOAD_PROPERTIES,
			nullptr,
			kPortalName,
			kPortalPath,
			kPortalSettingsInterface,
			self->cancellable,
			portal_proxy_ready_cb,
			g_object_ref(self));
}

static void request_portal_refresh(SystemThemePlugin *self,
                                   bool force_followup_if_in_flight) {
	if (self->disposed) {
		return;
	}

	switch (self->portal_proxy_state) {
		case kPortalProxyUninitialized:
			self->portal_read_queued = TRUE;
			ensure_portal_proxy_async(self);
			break;
		case kPortalProxyInitializing:
			self->portal_read_queued = TRUE;
			break;
		case kPortalProxyReady:
			if (self->portal_read_in_flight) {
				if (force_followup_if_in_flight) {
					self->portal_read_queued = TRUE;
				}
			} else {
				start_portal_read_async(self);
			}
			break;
		case kPortalProxyUnavailable:
			flush_pending_method_calls(self);
			if (self->is_listening) {
				schedule_reconcile_idle(self);
			}
			break;
	}
}

static void gnome_accent_changed_cb(GSettings *settings,
                                    const gchar *key,
                                    gpointer user_data) {
	SystemThemePlugin *self = SYSTEM_THEME_PLUGIN(user_data);
	if (self->disposed || !self->is_listening) {
		return;
	}

	if (self->portal_proxy_state == kPortalProxyUnavailable) {
		emit_resolved_color_if_changed(self);
		return;
	}

	request_portal_refresh(self, true);
}

static void style_updated_cb(GtkWidget *widget, gpointer user_data) {
	SystemThemePlugin *self = SYSTEM_THEME_PLUGIN(user_data);
	if (self->disposed || !self->is_listening) {
		return;
	}
	if (!self->portal_cache_initialized &&
		self->portal_proxy_state != kPortalProxyUnavailable) {
		return;
	}

	emit_resolved_color_if_changed(self);
}

static FlMethodErrorResponse *listen_cb(FlEventChannel *channel,
										FlValue *args,
										gpointer user_data) {
	SystemThemePlugin *self = SYSTEM_THEME_PLUGIN(user_data);
	stop_listening(self);
	if (self->disposed) {
		return nullptr;
	}
	self->is_listening = TRUE;

	connect_portal_signal_if_needed(self);

	if (ensure_gnome_settings(self)) {
		self->gnome_settings_handler_id = g_signal_connect_object(
				self->gnome_settings, "changed::accent-color",
				G_CALLBACK(gnome_accent_changed_cb), self,
				static_cast<GConnectFlags>(0));
		g_autofree gchar *armed =
				g_settings_get_string(self->gnome_settings, kAccentColorKey);
		(void)armed;
	}

	FlView *view = self->registrar != nullptr
					   ? fl_plugin_registrar_get_view(self->registrar)
					   : nullptr;
	if (view != nullptr) {
		GtkWidget *widget = GTK_WIDGET(view);
		g_weak_ref_set(&self->observed_widget, widget);
		self->style_updated_handler_id = g_signal_connect_object(
				widget, "style-updated", G_CALLBACK(style_updated_cb), self,
				static_cast<GConnectFlags>(0));
	}

	if (self->portal_proxy_state == kPortalProxyUnavailable) {
		schedule_reconcile_idle(self);
	} else {
		request_portal_refresh(self, false);
	}

	return nullptr;
}

static FlMethodErrorResponse *cancel_cb(FlEventChannel *channel,
										FlValue *args,
										gpointer user_data) {
	SystemThemePlugin *self = SYSTEM_THEME_PLUGIN(user_data);
	stop_listening(self);
	return nullptr;
}


// Called when a method call is received from Flutter.
static void system_theme_plugin_handle_method_call(
		SystemThemePlugin *self,
		FlMethodCall *method_call) {
	const gchar *method = fl_method_call_get_name(method_call);

	if (strcmp(method, "SystemTheme.accentColor") == 0) {
		if (self->disposed ||
			self->portal_proxy_state == kPortalProxyUnavailable) {
			SystemThemeColor color = {};
			const bool found = resolve_current_accent_color(self, &color);
			respond_to_method_call(self, method_call, found, color);
			return;
		}

		if (self->pending_method_calls != nullptr) {
			g_ptr_array_add(
					self->pending_method_calls, g_object_ref(method_call));
		}
		request_portal_refresh(self, false);
		return;
	}

	g_autoptr(FlMethodResponse) response =
			FL_METHOD_RESPONSE(fl_method_not_implemented_response_new());
	fl_method_call_respond(method_call, response, nullptr);
}

static void system_theme_plugin_dispose(GObject *object) {
	SystemThemePlugin *self = SYSTEM_THEME_PLUGIN(object);
	self->disposed = TRUE;
	stop_listening(self);

	if (self->cancellable != nullptr) {
		g_cancellable_cancel(self->cancellable);
		g_clear_object(&self->cancellable);
	}

	if (self->pending_method_calls != nullptr) {
		g_ptr_array_unref(self->pending_method_calls);
		self->pending_method_calls = nullptr;
	}

	g_clear_object(&self->portal_proxy);
	self->portal_proxy_state = kPortalProxyUninitialized;
	self->portal_read_in_flight = FALSE;
	self->portal_read_queued = FALSE;
	self->portal_cache_initialized = FALSE;
	self->portal_state_generation = 0;
	system_theme_color_state_reset(&self->portal_color_cache);
	system_theme_color_state_reset(&self->delivered_color_state);

	g_clear_object(&self->gnome_settings);
	self->gnome_settings_initialized = FALSE;
	g_clear_object(&self->event_channel);
	g_clear_object(&self->registrar);

	G_OBJECT_CLASS(system_theme_plugin_parent_class)->dispose(object);
}

static void system_theme_plugin_finalize(GObject *object) {
	SystemThemePlugin *self = SYSTEM_THEME_PLUGIN(object);
	g_weak_ref_clear(&self->observed_widget);

	G_OBJECT_CLASS(system_theme_plugin_parent_class)->finalize(object);
}

static void system_theme_plugin_class_init(SystemThemePluginClass *klass) {
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	object_class->dispose = system_theme_plugin_dispose;
	object_class->finalize = system_theme_plugin_finalize;
}

static void system_theme_plugin_init(SystemThemePlugin *self) {
	self->registrar = nullptr;
	self->event_channel = nullptr;
	self->portal_proxy = nullptr;
	self->portal_proxy_state = kPortalProxyUninitialized;
	self->portal_signal_handler_id = 0;
	self->cancellable = g_cancellable_new();
	self->disposed = FALSE;
	self->portal_read_in_flight = FALSE;
	self->portal_read_queued = FALSE;
	self->portal_cache_initialized = FALSE;
	self->portal_state_generation = 0;
	system_theme_color_state_reset(&self->portal_color_cache);
	self->gnome_settings = nullptr;
	self->gnome_settings_initialized = FALSE;
	self->gnome_settings_handler_id = 0;
	self->is_listening = FALSE;
	g_weak_ref_init(&self->observed_widget, nullptr);
	self->style_updated_handler_id = 0;
	self->reconcile_idle_id = 0;
	system_theme_color_state_reset(&self->delivered_color_state);
	self->pending_method_calls = g_ptr_array_new_with_free_func(g_object_unref);
}

static void method_call_cb(FlMethodChannel *channel, FlMethodCall *method_call,
						   gpointer user_data) {
	SystemThemePlugin *plugin = SYSTEM_THEME_PLUGIN(user_data);
	system_theme_plugin_handle_method_call(plugin, method_call);
}

void system_theme_plugin_register_with_registrar(FlPluginRegistrar *registrar) {
	SystemThemePlugin *plugin = SYSTEM_THEME_PLUGIN(
			g_object_new(system_theme_plugin_get_type(), nullptr));
	plugin->registrar = FL_PLUGIN_REGISTRAR(g_object_ref(registrar));

	g_autoptr(FlStandardMethodCodec) codec = fl_standard_method_codec_new();
	g_autoptr(FlMethodChannel) channel =
			fl_method_channel_new(fl_plugin_registrar_get_messenger(registrar),
								  "system_theme",
								  FL_METHOD_CODEC(codec));
	fl_method_channel_set_method_call_handler(channel, method_call_cb,
											  g_object_ref(plugin),
											  g_object_unref);

	plugin->event_channel = fl_event_channel_new(
			fl_plugin_registrar_get_messenger(registrar),
			"system_theme_events/switch_callback",
			FL_METHOD_CODEC(codec));
	fl_event_channel_set_stream_handlers(plugin->event_channel,
										 listen_cb,
										 cancel_cb,
										 g_object_ref(plugin),
										 g_object_unref);

	g_object_unref(plugin);
}
