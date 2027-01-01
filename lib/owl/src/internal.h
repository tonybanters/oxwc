#ifndef OWL_INTERNAL_H
#define OWL_INTERNAL_H

#include <owl/owl.h>
#include <wayland-server-core.h>
#include <xkbcommon/xkbcommon.h>
#include <xf86drmMode.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdint.h>

#define OWL_MAX_OUTPUTS 8
#define OWL_MAX_WINDOWS 256
#define OWL_MAX_CALLBACKS 16
#define OWL_MAX_WORKSPACES 32
#define OWL_MAX_LAYER_SURFACES 64
#define OWL_MAX_DMABUF_PLANES 4
#define OWL_MAX_DRM_FORMATS 64
#define OWL_MAX_INPUT_DEVICES 64

typedef enum owl_buffer_type {
	OWL_BUFFER_SHM,
	OWL_BUFFER_DMABUF,
} owl_buffer_type;

typedef struct owl_session owl_session;

typedef struct owl_scroll {
	uint32_t source;
	bool has[2];
	double value[2];
	int32_t v120[2];
} owl_scroll;

typedef struct owl_drm_format {
	uint32_t format;
	uint64_t *modifiers;
	int modifier_count;
} owl_drm_format;


typedef struct owl_shm_pool {
	owl_display *display;
	struct wl_resource *resource;
	int fd;
	void *data;
	int32_t size;
	int ref_count;
} owl_shm_pool;

typedef struct owl_shm_buffer {
	struct wl_resource *resource;
	owl_shm_pool *pool;
	int32_t offset;
	int32_t width;
	int32_t height;
	int32_t stride;
	uint32_t format;
	bool busy;
} owl_shm_buffer;

typedef struct owl_dmabuf_buffer {
	struct wl_resource *resource;
	owl_display *display;
	int32_t width;
	int32_t height;
	uint32_t format;
	uint32_t flags;
	int plane_count;
	int fds[OWL_MAX_DMABUF_PLANES];
	uint32_t offsets[OWL_MAX_DMABUF_PLANES];
	uint32_t strides[OWL_MAX_DMABUF_PLANES];
	uint64_t modifier;
	void *egl_image;
	uint32_t texture_id;
	bool failed;
} owl_dmabuf_buffer;

typedef struct owl_dmabuf_params {
	owl_display *display;
	struct wl_resource *resource;
	int fds[OWL_MAX_DMABUF_PLANES];
	uint32_t offsets[OWL_MAX_DMABUF_PLANES];
	uint32_t strides[OWL_MAX_DMABUF_PLANES];
	uint64_t modifier;
	int plane_count;
	bool planes_set[OWL_MAX_DMABUF_PLANES];
	bool used;
} owl_dmabuf_params;

typedef struct owl_viewport {
	struct wl_resource *resource;
	struct owl_surface *surface;
} owl_viewport;

typedef struct owl_viewport_state {
	bool has_src;
	double src_x, src_y, src_width, src_height;
	bool has_dst;
	int32_t dst_width, dst_height;
} owl_viewport_state;

typedef struct owl_surface_state {
	owl_buffer_type buffer_type;
	void *buffer;
	owl_viewport_state viewport;
	int32_t buffer_x;
	int32_t buffer_y;
	int32_t buffer_scale;
	bool buffer_attached;
	struct wl_list frame_callbacks;
	int32_t damage_x;
	int32_t damage_y;
	int32_t damage_width;
	int32_t damage_height;
	bool has_damage;
} owl_surface_state;

typedef struct owl_region_op {
	int32_t x;
	int32_t y;
	int32_t width;
	int32_t height;
	bool subtract;
	struct wl_list link;
} owl_region_op;

typedef struct owl_surface {
	owl_display *display;
	struct wl_resource *resource;
	owl_surface_state pending;
	owl_surface_state current;
	uint32_t texture_id;
	int32_t texture_width;
	int32_t texture_height;
	bool has_content;
	owl_output *output;
	float sent_scale;
	struct wl_resource *fractional_scale_resource;
	struct owl_dmabuf_buffer *held_dmabuf;
	struct wl_list link;
	owl_viewport *viewport;
	struct owl_surface *parent;
	struct wl_resource *subsurface_resource;
	int32_t sub_x;
	int32_t sub_y;
	struct wl_list children;
	struct wl_list child_link;
	bool input_region_set;
	struct wl_list input_region;
} owl_surface;

typedef struct owl_positioner {
	int32_t width;
	int32_t height;
	int32_t anchor_x;
	int32_t anchor_y;
	int32_t anchor_width;
	int32_t anchor_height;
	uint32_t anchor;
	uint32_t gravity;
	uint32_t constraint_adjustment;
	int32_t offset_x;
	int32_t offset_y;
	bool reactive;
} owl_positioner;

typedef struct owl_popup {
	owl_display *display;
	struct wl_resource *resource;
	owl_window *window;
	owl_window *parent_window;
	struct owl_popup *parent_popup;
	owl_layer_surface *parent_layer;
	owl_positioner positioner;
	int x;
	int y;
	int width;
	int height;
	bool grabbed;
	bool mapped;
	struct wl_list link;
} owl_popup;

typedef struct owl_frame_callback {
	struct wl_resource *resource;
	struct wl_list link;
} owl_frame_callback;

typedef struct {
	owl_window_callback callback;
	void *data;
} window_callback_entry;

typedef struct {
	owl_input_callback callback;
	void *data;
} input_callback_entry;

typedef struct {
	owl_output_callback callback;
	void *data;
} output_callback_entry;

typedef struct {
	owl_layer_surface_callback callback;
	void *data;
} layer_surface_callback_entry;

typedef struct {
	owl_workspace_callback callback;
	void *data;
} workspace_callback_entry;

typedef struct {
	owl_gesture_callback callback;
	void *data;
} gesture_callback_entry;

typedef enum {
	OWL_SCREENCOPY_FRAME_PENDING,
	OWL_SCREENCOPY_FRAME_COPYING,
	OWL_SCREENCOPY_FRAME_FAILED,
} owl_screencopy_frame_state;

typedef struct owl_screencopy_frame {
	owl_display *display;
	struct wl_resource *resource;
	owl_output *output;
	owl_screencopy_frame_state state;
	int32_t x, y, width, height;
	bool overlay_cursor;
	bool with_damage;
	owl_shm_buffer *buffer;
	struct owl_dmabuf_buffer *dmabuf;
} owl_screencopy_frame;

#define OWL_MAX_SCREENCOPY_FRAMES 16
#define OWL_MAX_MIME_TYPES 32

typedef struct owl_data_source {
	owl_display *display;
	struct wl_resource *resource;
	char *mime_types[OWL_MAX_MIME_TYPES];
	int mime_type_count;
	uint32_t dnd_actions;
	uint32_t current_dnd_action;
	bool actions_set;
	bool control;
	struct wl_list offers;
} owl_data_source;

typedef struct owl_data_offer {
	owl_display *display;
	struct wl_resource *resource;
	owl_data_source *source;
	uint32_t dnd_actions;
	uint32_t preferred_dnd_action;
	bool in_ask;
	struct wl_list link;
} owl_data_offer;

typedef struct owl_primary_source {
	owl_display *display;
	struct wl_resource *resource;
	char *mime_types[OWL_MAX_MIME_TYPES];
	int mime_type_count;
	bool control;
	struct wl_list offers;
} owl_primary_source;

typedef struct owl_primary_offer {
	owl_display *display;
	struct wl_resource *resource;
	owl_primary_source *source;
	struct wl_list link;
} owl_primary_offer;

typedef struct owl_drag {
	owl_display *display;
	owl_data_source *source;
	owl_surface *origin;
	owl_surface *icon;
	owl_surface *focus;
	owl_data_offer *offer;
	uint32_t serial;
	double x, y;
	bool active;
} owl_drag;

typedef struct owl_session_lock {
	owl_display *display;
	struct wl_resource *resource;
	bool locked;
} owl_session_lock;

typedef struct owl_session_lock_surface {
	owl_display *display;
	owl_session_lock *lock;
	struct wl_resource *resource;
	owl_surface *surface;
	owl_output *output;
	uint32_t pending_serial;
	bool configured;
} owl_session_lock_surface;

#define OWL_MAX_LOCK_SURFACES 8

typedef struct owl_idle_notification {
	owl_display *display;
	struct wl_resource *resource;
	struct wl_event_source *timer;
	uint32_t timeout_ms;
	bool idled;
	struct wl_list link;
} owl_idle_notification;

typedef struct owl_idle_inhibitor {
	owl_display *display;
	struct wl_resource *resource;
	owl_surface *surface;
	struct wl_list link;
} owl_idle_inhibitor;

typedef struct owl_activation_token {
	owl_display *display;
	struct wl_resource *resource;
	char *token;
	bool committed;
	struct wl_list link;
} owl_activation_token;

typedef struct owl_foreign_manager {
	owl_display *display;
	struct wl_resource *resource;
	struct wl_list link;
} owl_foreign_manager;

typedef struct owl_foreign_handle {
	owl_display *display;
	struct wl_resource *resource;
	owl_window *window;
	struct wl_list link;
} owl_foreign_handle;

typedef struct owl_xwayland owl_xwayland;

typedef struct owl_data_device {
	owl_display *display;
	struct wl_resource *resource;
	struct wl_client *client;
	struct wl_list link;
} owl_data_device;

typedef struct owl_primary_device {
	owl_display *display;
	struct wl_resource *resource;
	struct wl_client *client;
	struct wl_list link;
} owl_primary_device;

struct owl_display {
	struct wl_display *wayland_display;
	struct wl_event_loop *event_loop;
	const char *socket_name;
	bool running;
	bool headless;
	struct wl_event_source *headless_frame_timer;

	owl_session *session;
	int drm_fd;
	struct gbm_device *gbm_device;
	void *egl_display;
	void *egl_context;
	void *egl_config;

	struct libinput *libinput;
	struct udev *udev;
	struct xkb_context *xkb_context;
	struct xkb_keymap *xkb_keymap;
	struct xkb_state *xkb_state;
	uint32_t modifier_state;
	int32_t keyboard_repeat_rate;
	int32_t keyboard_repeat_delay;
	bool xkb_custom;
	struct libinput_device *input_devices[OWL_MAX_INPUT_DEVICES];
	int input_device_count;
	bool tap_to_click;
	bool natural_scroll;
	char *accel_profile;
	char *touchpad_accel_profile;
	double pointer_accel;
	double touchpad_pointer_accel;
	float scroll_factor;
	float touchpad_scroll_factor;
	int32_t scroll_accumulated[2];

	owl_output *outputs[OWL_MAX_OUTPUTS];
	int output_count;
	owl_output *pointer_output;

	struct wl_list windows;
	int window_count;

	struct wl_list popups;
	owl_popup *popup_grab;
	bool popup_grab_swallow_release;

	struct wl_list surfaces;
	struct wl_list output_resources;
	struct wl_list xdg_output_resources;
	int surface_count;
	struct wl_global *compositor_global;
	struct wl_global *shm_global;
	struct wl_global *subcompositor_global;
	struct wl_global *data_device_manager_global;

	window_callback_entry window_callbacks[12][OWL_MAX_CALLBACKS];
	int window_callback_count[12];

	input_callback_entry input_callbacks[5][OWL_MAX_CALLBACKS];
	int input_callback_count[5];

	output_callback_entry output_callbacks[3][OWL_MAX_CALLBACKS];
	int output_callback_count[3];

	layer_surface_callback_entry layer_surface_callbacks[4][OWL_MAX_CALLBACKS];
	int layer_surface_callback_count[4];

	owl_layer_surface *layer_surfaces[OWL_MAX_LAYER_SURFACES];
	int layer_surface_count;
	struct wl_global *layer_shell_global;

	struct wl_list workspaces;
	int workspace_count;
	struct wl_global *workspace_manager_global;
	struct wl_list workspace_manager_resources;
	struct wl_list workspace_group_resources;

	workspace_callback_entry workspace_callbacks[3][OWL_MAX_CALLBACKS];
	int workspace_callback_count[3];

	gesture_callback_entry gesture_callbacks[3][OWL_MAX_CALLBACKS];
	int gesture_callback_count[3];

	struct wl_event_source *libinput_event_source;
	struct wl_event_source *signal_sources[2];
	struct wl_event_source *headless_input_source;

	struct wl_global *seat_global;
	struct wl_list keyboards;
	struct wl_list pointers;
	owl_surface *keyboard_focus;
	owl_surface *pointer_focus;
	double pointer_x;
	double pointer_y;
	int keymap_fd;
	uint32_t keymap_size;

	owl_surface *cursor_surface;
	int32_t cursor_hotspot_x;
	int32_t cursor_hotspot_y;
	uint32_t cursor_shape;
	uint32_t cursor_generation;
	bool cursor_hidden;
	struct wl_global *cursor_shape_manager_global;

	struct wl_global *idle_notifier_global;
	struct wl_global *idle_inhibit_manager_global;
	struct wl_list idle_notifications;
	struct wl_list idle_inhibitors;

	struct wl_global *activation_global;
	struct wl_list activation_tokens;
	uint32_t activation_token_serial;

	struct wl_global *foreign_manager_global;
	struct wl_list foreign_managers;
	struct wl_list foreign_handles;

	owl_xwayland *xwayland;
	bool xwayland_unscaled;

	struct udev_monitor *drm_monitor;
	struct wl_event_source *drm_monitor_source;

	owl_render_callback render_callback;
	void *render_callback_data;

	struct wl_global *screencopy_manager_global;
	owl_screencopy_frame *screencopy_frames[OWL_MAX_SCREENCOPY_FRAMES];
	int screencopy_frame_count;

	struct wl_list data_devices;
	owl_data_source *clipboard_source;
	uint32_t clipboard_serial;

	struct wl_global *primary_selection_manager_global;
	struct wl_list primary_devices;
	owl_primary_source *primary_source;
	uint32_t primary_serial;

	struct wl_global *data_control_manager_global;
	struct wl_list data_control_devices;

	owl_drag current_drag;

	struct wl_global *dmabuf_global;
	owl_drm_format dmabuf_formats[OWL_MAX_DRM_FORMATS];
	int dmabuf_format_count;
	bool dmabuf_import_supported;

	struct wl_global *viewporter_global;

	struct wl_global *session_lock_manager_global;
	owl_session_lock *session_lock;
	owl_session_lock_surface *lock_surfaces[OWL_MAX_LOCK_SURFACES];
	int lock_surface_count;
	bool locked;

	owl_render_target current_render_target;
};

void owl_output_init(owl_display *display);
void owl_output_cleanup(owl_display *display);
void owl_output_render_frame(owl_output *output);

void owl_input_init(owl_display *display);
void owl_input_cleanup(owl_display *display);
void owl_input_process_events(owl_display *display);

void owl_render_init(owl_display *display);
void owl_render_cleanup(owl_display *display);
void owl_render_frame(owl_display *display, owl_output *output);
bool owl_pointer_focus_is_client(owl_display *display, struct wl_client *client);
owl_surface *owl_surface_at(owl_display *display, double x, double y);

void owl_scale_init(owl_display *display);
void owl_scale_cleanup(owl_display *display);
void owl_scale_output_removed(owl_display *display, owl_output *output);
void owl_surface_get_size(owl_surface *surface, int *width, int *height);
void owl_surface_set_output(owl_surface *surface, owl_output *output);
void owl_update_surface_outputs(owl_display *display);
void owl_pointer_constraints_init(owl_display *display);
void owl_pointer_constraints_cleanup(owl_display *display);
void owl_pointer_constraints_focus_changed(owl_display *display, owl_surface *surface);
void owl_pointer_constraints_surface_destroyed(owl_display *display, owl_surface *surface);
bool owl_pointer_is_locked(owl_display *display);
void owl_pointer_confine(owl_display *display, double old_x, double old_y);
void owl_relative_pointer_send(
        owl_display *display,
        uint64_t time_usec,
        double dx,
        double dy,
        double dx_unaccel,
        double dy_unaccel
    );

void owl_invoke_window_callback(owl_display *display, owl_window_event type, owl_window *window);
bool owl_invoke_input_callback(owl_display *display, owl_input_event type, owl_input *input);
void owl_invoke_output_callback(owl_display *display, owl_output_event type, owl_output *output);

void owl_surface_init(owl_display *display);
void owl_surface_cleanup(owl_display *display);
owl_surface *owl_surface_from_resource(struct wl_resource *resource);
void owl_surface_send_frame_done(owl_display *display, uint32_t time);
void owl_output_drop_buffers(owl_output *output);

void owl_xdg_shell_init(owl_display *display);
void owl_xdg_shell_cleanup(owl_display *display);
void owl_xdg_toplevel_send_configure(owl_window *window, int width, int height);
void owl_xdg_toplevel_send_close(owl_window *window);
void owl_window_map(owl_window *window);

void owl_layer_shell_init(owl_display *display);
void owl_layer_shell_cleanup(owl_display *display);
void owl_invoke_layer_surface_callback(
        owl_display *display,
        owl_layer_surface_event type,
        owl_layer_surface *surface
    );
void owl_layer_surface_send_initial_configure(owl_layer_surface *ls);

void owl_seat_init(owl_display *display);
void owl_seat_cleanup(owl_display *display);
void owl_seat_set_keyboard_focus(owl_display *display, owl_surface *surface);
void owl_seat_set_pointer_focus(
        owl_display *display,
        owl_surface *surface,
        double x,
        double y
    );
void owl_seat_send_key(owl_display *display, uint32_t key, uint32_t state);
void owl_seat_send_modifiers(owl_display *display);
void owl_seat_send_pointer_motion(owl_display *display, double x, double y);
void owl_seat_send_pointer_button(owl_display *display, uint32_t button, uint32_t state);
void owl_seat_send_pointer_scroll(owl_display *display, const owl_scroll *scroll);

void owl_popup_get_position(owl_popup *popup, int *x, int *y);
owl_window *owl_popup_root_window(owl_popup *popup);
bool owl_popup_surface_at(
        owl_display *display,
        double px,
        double py,
        owl_surface **out_surface,
        double *out_x,
        double *out_y
    );
void owl_popup_dismiss_grab(owl_display *display);
void owl_layer_surface_get_origin(owl_layer_surface *ls, int *x, int *y);

uint32_t owl_render_upload_texture(owl_display *display, owl_surface *surface);
void owl_render_surface(
        owl_display *display,
        owl_surface *surface,
        int x,
        int y
    );
void owl_render_surface_tree(
        owl_display *display,
        owl_surface *surface,
        int x,
        int y
    );

void owl_workspace_init(owl_display *display);
void owl_workspace_cleanup(owl_display *display);
void owl_invoke_workspace_callback(
        owl_display *display,
        owl_workspace_event type,
        owl_workspace *workspace
    );

void owl_decoration_init(owl_display *display);
void owl_decoration_cleanup(owl_display *display);

void owl_invoke_gesture_callback(
        owl_display *display,
        owl_gesture_event type,
        owl_gesture *gesture
    );

void owl_screencopy_init(owl_display *display);
void owl_screencopy_cleanup(owl_display *display);
void owl_screencopy_do_copy(owl_screencopy_frame *frame);
void owl_screencopy_drop_buffer(owl_display *display, void *buffer);

void owl_selection_init(owl_display *display);
void owl_selection_send_offer(owl_display *display, struct wl_client *client);
void owl_primary_selection_init(owl_display *display);
void owl_primary_selection_cleanup(owl_display *display);
void owl_primary_send_offer(owl_display *display, struct wl_client *client);
void owl_selection_set(owl_display *display, owl_data_source *source);
void owl_primary_set(owl_display *display, owl_primary_source *source);
void owl_data_source_send(owl_data_source *source, const char *mime_type, int fd);
void owl_data_source_release(owl_data_source *source);
void owl_primary_source_send(owl_primary_source *source, const char *mime_type, int fd);
void owl_primary_source_release(owl_primary_source *source);
void owl_data_control_init(owl_display *display);
void owl_data_control_cleanup(owl_display *display);
void owl_data_control_send_selection(owl_display *display);
void owl_data_control_send_primary(owl_display *display);
void owl_drag_start(
    owl_display *display,
    owl_data_source *source,
    owl_surface *origin,
    owl_surface *icon,
    uint32_t serial
);
void owl_drag_update(owl_display *display, uint32_t time, double x, double y);
void owl_drag_drop(owl_display *display);
void owl_drag_cancel(owl_display *display);

void owl_dmabuf_init(owl_display *display);
void owl_dmabuf_cleanup(owl_display *display);
bool owl_dmabuf_import(owl_display *display, owl_dmabuf_buffer *buffer);
void owl_dmabuf_buffer_destroy(owl_dmabuf_buffer *buffer);
void owl_surface_release_dmabuf(owl_surface *surface);
void owl_surface_release_texture(owl_surface *surface);

typedef struct owl_log {
	FILE *file;
	const char *path;
	long size;
} owl_log;

void owl_log_write(owl_log *log, const char *fmt, va_list args);

void owl_session_lock_init(owl_display *display);
void owl_session_lock_cleanup(owl_display *display);

void owl_vt_switch(owl_display *display, int vt);

owl_window *owl_window_from_surface(owl_display *display, owl_surface *surface);
owl_surface *owl_surface_tree_at(
        owl_surface *surface,
        double x,
        double y,
        double *local_x,
        double *local_y
    );
bool owl_surface_accepts_input(owl_surface *surface, double x, double y);

void owl_idle_init(owl_display *display);
void owl_idle_cleanup(owl_display *display);
void owl_idle_notify_activity(owl_display *display);
void owl_idle_inhibitor_surface_destroyed(owl_display *display, owl_surface *surface);

void owl_activation_init(owl_display *display);
void owl_activation_cleanup(owl_display *display);

void owl_foreign_toplevel_init(owl_display *display);
void owl_foreign_toplevel_cleanup(owl_display *display);
void owl_foreign_toplevel_map(owl_display *display, owl_window *window);
void owl_foreign_toplevel_update_title(owl_display *display, owl_window *window);
void owl_foreign_toplevel_update_app_id(owl_display *display, owl_window *window);
void owl_foreign_toplevel_update_state(owl_display *display, owl_window *window);
void owl_foreign_toplevel_closed(owl_display *display, owl_window *window);

void owl_cursor_shape_init(owl_display *display);
void owl_cursor_shape_cleanup(owl_display *display);
const uint8_t *owl_cursor_shape_image(
        uint32_t shape,
        int *width,
        int *height,
        int *hotspot_x,
        int *hotspot_y
    );
void owl_render_builtin_cursor(owl_display *display, int x, int y);

bool owl_xwayland_init(owl_display *display);
void owl_xwayland_cleanup(owl_display *display);
void owl_xwayland_surface_committed(owl_display *display, owl_surface *surface);
void owl_xwayland_surface_destroyed(owl_display *display, owl_surface *surface);
void owl_xwayland_window_focus(owl_window *window);
void owl_xwayland_window_configure(
        owl_window *window,
        int x,
        int y,
        int width,
        int height
    );
void owl_xwayland_window_close(owl_window *window);
bool owl_xwayland_is_client(owl_display *display, struct wl_client *client);
bool owl_xwayland_client_unscaled(owl_display *display, struct wl_client *client);
void owl_xwayland_output_origin(
        owl_display *display,
        owl_output *output,
        int *x,
        int *y
    );
void owl_xwayland_outputs_changed(owl_display *display);
void owl_xwayland_cursor_theme_changed(owl_display *display);
void owl_outputs_resend_xwayland(owl_display *display);
float owl_surface_unscaled_factor(owl_surface *surface);
void owl_xwayland_window_set_fullscreen(owl_window *window, bool fullscreen);

bool owl_session_init(owl_display *display);
void owl_session_cleanup(owl_display *display);
int owl_session_open_device(owl_display *display, const char *path);
void owl_session_close_device(owl_display *display, int fd);
bool owl_session_is_active(owl_display *display);
bool owl_session_take_needs_redraw(owl_display *display);

#endif
