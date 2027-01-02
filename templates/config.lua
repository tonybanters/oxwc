---@module 'oxwc'
-- oxwc configuration
-- Saving this file reloads it. A Lua error keeps the previous config running
-- and shows a notification. The Lua language server reads lib/oxwc.lua next
-- to this file for autocomplete and type checking.

-- "Mod4" is Super, "Mod1" is Alt. "Shift" and "Control" combine with either.
local modkey = "Mod4"
local terminal = "foot"

local colors = {
    fg = "#c0cbf5",
    bg = "#1a1b26",
    blue = "#7aa2f7",
    lavender = "#929dcc",
    grey = "#4d4d4d",
    dark = "#414565",
    cyan = "#0db9d7",
    green = "#9ece6a",
    red = "#f7768e",
    purple = "#ad8ee6",
}

local tags = { "1", "2", "3", "4", "5", "6", "7", "8", "9" }

-- Basics
oxwc.set_terminal(terminal)
oxwc.set_modkey(modkey)
oxwc.set_tags(tags)
oxwc.set_tag_back_and_forth(true)
-- Switch to the destination tag when moving a window
oxwc.set_follow_on_window_move(false)
-- The pointer jumps to the window that gets keyboard focus, and follows a window sent to another monitor
oxwc.set_warp_cursor(true)
oxwc.set_warp_cursor_on_send(true)
-- Moving the pointer into a window focuses it
oxwc.set_focus_follows_mouse(true)
-- X11 apps and games draw in real pixels on a scaled monitor instead of being stretched
-- oxwc.set_xwayland_unscaled(true)
oxwc.set_repeat_rate(35, 200)
-- oxwc.set_cursor_theme("Adwaita", 24)
oxwc.autostart({ "oxwc-bar" })

-- Layouts: "scrolling" (niri style strip) and "tiling" (dwm master/stack)
oxwc.set_layout("scrolling")
oxwc.set_tag_layout(2, "tiling")
oxwc.set_layout_symbol("scrolling", "[S]")
oxwc.set_layout_symbol("tiling", "[T]")
oxwc.layout.set_master_factor(0.55)
oxwc.layout.set_num_master(1)
oxwc.set_floating_position("center")

-- Appearance
oxwc.border.set_width(2)
oxwc.border.set_focused_color(colors.lavender)
oxwc.border.set_unfocused_color(colors.grey)
oxwc.gaps.set_inner(10)
oxwc.gaps.set_outer(10)
oxwc.gaps.set_smart(false)

-- Input
oxwc.input.keyboard({ layout = "us", variant = "", options = "" })
oxwc.input.touchpad({ tap = true, natural_scroll = false, accel_profile = "adaptive" })
-- oxwc.input.mouse({ scroll_factor = 1.5 })

-- Window rules: match on app_id (class works too) or title
oxwc.rule.add({ app_id = "pavucontrol", floating = true })
oxwc.rule.add({ app_id = "mpv", width = 0.66 })
-- oxwc.rule.add({ app_id = "firefox", tag = 2 })
-- oxwc.rule.add({ title = "Picture-in-Picture", floating = true })

-- Bar
oxwc.bar.set_font("monospace:style=Bold:size=10")
oxwc.bar.set_position("top")
oxwc.bar.set_height(30)
oxwc.bar.set_scheme_normal(colors.fg, colors.bg, colors.bg)
oxwc.bar.set_scheme_occupied(colors.fg, colors.dark, colors.dark)
oxwc.bar.set_scheme_selected(colors.bg, colors.blue, colors.blue)
oxwc.bar.set_scheme_urgent(colors.bg, colors.red, colors.red)
oxwc.bar.set_blocks({
    oxwc.bar.block.ram({ format = "RAM {used}/{total}", interval = 5, color = colors.blue, underline = true }),
    oxwc.bar.block.battery({
        format = "Bat: {}%",
        charging = "+ Bat: {}%",
        discharging = "- Bat: {}%",
        full = "✓ Bat: {}%",
        interval = 30,
        color = colors.green,
        underline = true,
    }),
    oxwc.bar.block.shell({ format = "{}", command = "uname -r", interval = 999999, color = colors.purple }),
    oxwc.bar.block.datetime({ date_format = "%a %b %d  %H:%M", interval = 60, color = colors.cyan, underline = true }),
})

-- Keybindings: oxwc.key.bind(modifiers, key, action [, description])
-- Actions come from the oxwc.* tables or are plain Lua functions.
local key = oxwc.key

key.bind({ modkey }, "Return", oxwc.spawn_terminal(), "Open terminal")
key.bind({ modkey }, "D", oxwc.spawn("rofi -show drun"), "Launcher")
key.bind({ modkey }, "Q", oxwc.client.kill(), "Close window")
key.bind({ modkey, "Shift" }, "Q", oxwc.quit(), "Quit oxwc")
key.bind({ modkey, "Shift" }, "R", oxwc.reload(), "Reload config")
key.bind({ modkey, "Shift" }, "Slash", oxwc.show_keybinds(), "Show keybinds")

key.bind({ modkey }, "H", oxwc.client.focus_stack(-1), "Focus previous")
key.bind({ modkey }, "L", oxwc.client.focus_stack(1), "Focus next")
key.bind({ modkey, "Shift" }, "H", oxwc.client.move_stack(-1), "Move window back")
key.bind({ modkey, "Shift" }, "L", oxwc.client.move_stack(1), "Move window forward")

key.bind({ modkey }, "Space", oxwc.client.toggle_floating(), "Toggle floating")
key.bind({ modkey, "Shift" }, "F", oxwc.client.toggle_fullscreen(), "Toggle fullscreen")
key.bind({ modkey }, "F", oxwc.layout.maximize(), "Maximize column")
key.bind({ modkey }, "Minus", oxwc.layout.cycle_width(-1), "Narrower column")
key.bind({ modkey }, "Equal", oxwc.layout.cycle_width(1), "Wider column")

key.bind({ modkey }, "S", oxwc.layout.set("scrolling"), "Scrolling layout")
key.bind({ modkey }, "T", oxwc.layout.set("tiling"), "Tiling layout")
key.bind({ modkey }, "N", oxwc.layout.cycle(), "Next layout")
key.bind({ modkey }, "BracketLeft", oxwc.set_master_factor(-5), "Shrink master")
key.bind({ modkey }, "BracketRight", oxwc.set_master_factor(5), "Grow master")
key.bind({ modkey }, "I", oxwc.inc_num_master(1), "More masters")
key.bind({ modkey }, "O", oxwc.inc_num_master(-1), "Fewer masters")
key.bind({ modkey }, "A", oxwc.toggle_gaps(), "Toggle gaps")
key.bind({ modkey }, "B", oxwc.toggle_bar(), "Toggle bar")

key.bind({ modkey }, "Comma", oxwc.monitor.focus(-1), "Focus previous monitor")
key.bind({ modkey }, "Period", oxwc.monitor.focus(1), "Focus next monitor")
key.bind({ modkey, "Shift" }, "Comma", oxwc.monitor.tag(-1), "Send to previous monitor")
key.bind({ modkey, "Shift" }, "Period", oxwc.monitor.tag(1), "Send to next monitor")

key.bind({ modkey }, "Tab", oxwc.tag.view_next_nonempty(), "Next occupied tag")
key.bind({ modkey, "Shift" }, "Tab", oxwc.tag.view_prev_nonempty(), "Previous occupied tag")

-- Tags are 0-indexed in the API, so tag "1" is index 0
for i = 1, #tags do
    local k = tostring(i % 10)
    key.bind({ modkey }, k, oxwc.tag.view(i - 1))
    key.bind({ modkey, "Shift" }, k, oxwc.tag.move_to(i - 1))
    key.bind({ modkey, "Control" }, k, oxwc.tag.toggle_view(i - 1))
    key.bind({ modkey, "Control", "Shift" }, k, oxwc.tag.toggle(i - 1))
end

-- Chords: press the first key with its modifiers, then the rest within two seconds
key.chord({ modkey }, "X", "F", oxwc.spawn("firefox"), "Launch firefox")
key.chord({ modkey }, "X", "T", oxwc.spawn_terminal(), "Launch terminal")

-- Any Lua function works as an action
key.bind({ modkey, "Shift" }, "S", function()
    os.execute("grim ~/screenshot-$(date +%s).png &")
end, "Screenshot")

-- Outputs (optional)
-- oxwc.output.set("DP-1", { mode = "2560x1440@144", position = { x = 0, y = 0 }, scale = 1 })
-- oxwc.output.set("eDP-1", { position = { x = 2560, y = 0 }, transform = "90", off = false })
