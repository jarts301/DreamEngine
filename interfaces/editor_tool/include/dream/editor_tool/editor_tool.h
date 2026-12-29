#pragma once

#include "dream/core/math/bounds.h"
#include "dream/core/math/matrix.h"
#include "dream/core/math/quaternion.h"
#include "dream/core/math/vector.h"
#include "dream/debug_ui/debug_ui.h"

#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace dream::editor_tool {

// What the pointer does in the editor's scene view (ADR 0176), such as handles that move, turn and
// scale the selected entities. The first in the project's list that can be used is the one:
//
//     [modules.windows]
//     editor_tool = ["handles", "null"]

// A selected entity, placed as its scene file says: relative to its parent.
struct Item {
    std::string name;
    core::Vec3 position;
    core::Quat rotation;
    core::Vec3 scale{1.0f, 1.0f, 1.0f};
    // Where its parent is in the world, or the identity without one.
    core::Mat4 parent;
};

// A place on what is in the scene.
struct Surface {
    core::Vec3 point;
    // Of length 1, toward where it was looked at from.
    core::Vec3 normal;
};

struct Frame {
    core::Vec3 eye;
    // Where the pointer points in the world: a line from the eye, of length 1.
    core::Vec3 direction;
    // How large a pixel is, one meter from the eye. As far again, it is twice as large.
    float pixel = 0.001f;
    // The main pointer button. `pressed` only in the frame it went down in the view.
    bool pressed = false;
    bool held = false;
    // Whether snapping is the other way around while this is held.
    bool flip_snap = false;
};

// The scene, as a tool sees and changes it.
class ToolScene {
public:
    virtual ~ToolScene() = default;

    // The selected entities, the main one last, without those inside another selected one, as
    // they move with it.
    [[nodiscard]] virtual std::vector<Item> selected() const = 0;
    // Puts them there. Between begin_step and end_step, every change undoes as one.
    virtual void place(std::span<const Item> items) = 0;
    virtual void begin_step() = 0;
    virtual void end_step() = 0;

    // The box around the selected ones' models, in the world. Empty when they have none.
    [[nodiscard]] virtual core::Aabb bounds() const = 0;
    // What a line meets first, other than the selected ones.
    [[nodiscard]] virtual std::optional<Surface> surface(core::Vec3 origin,
                                                         core::Vec3 direction) const = 0;

    // Drawn this frame, over everything.
    virtual void line(core::Vec3 from, core::Vec3 to, core::Vec4 color) = 0;
};

class EditorTool {
public:
    static constexpr std::string_view k_module_interface = "editor_tool";

    virtual ~EditorTool() = default;

    // Once a frame. Returns whether the pointer is over the tool or used by it, so a click doesn't
    // select what is behind.
    virtual bool update(const Frame& frame, ToolScene& scene) = 0;

    // A key of the editor's: "move", "turn", "scale", "own_axes", "snap", "drop" or "cancel".
    // Returns whether the tool did something with it.
    virtual bool command(std::string_view name, ToolScene& scene) = 0;

    // Its buttons, in one line of the editor's toolbar.
    virtual void draw_options(debug_ui::DebugUi& ui) = 0;
};

} // namespace dream::editor_tool
