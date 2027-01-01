#pragma once

#include "dream/core/handle.h"
#include "dream/core/result.h"
#include "dream/platform/platform.h"
#include "dream/ui/draw_list.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace dream::ui {

// The interface players see: menus and HUDs, written as documents and style sheets, such as RmlUi's
// HTML-like RML with CSS.

struct DocumentTag;
using DocumentHandle = core::Handle<DocumentTag>;

// For backends, which keep their own types in a core::HandlePool.
template <typename To, typename From>
[[nodiscard]] constexpr core::Handle<To> handle_cast(core::Handle<From> handle) noexcept {
    return core::Handle<To>{.index = handle.index, .generation = handle.generation};
}

// A step through a menu without a pointer, such as from a gamepad's d-pad and its south button
// (ADR 0073).
enum class Navigation : std::uint8_t { Up, Down, Left, Right, Accept };

// Something the player did to an element with an id.
struct UiEvent {
    // Click: a press and release on the element. Change: a form control's value changed, as
    // `value`. Submit: a form was sent.
    enum class Kind : std::uint8_t { Click, Change, Submit };

    Kind kind = Kind::Click;
    DocumentHandle document;
    std::string element_id;
    std::string value;
};

// The text field with the focus.
struct TextField {
    DocumentHandle document;
    std::string element_id;
    // Its area is in the interface's own pixels, without FrameInfo's margins.
    platform::TextInput input;
};

class GameUi {
public:
    static constexpr std::string_view k_module_interface = "ui";

    virtual ~GameUi() = default;

    // Call once. `host` must outlive this object.
    [[nodiscard]] virtual core::Result<void> initialize(Host& host) = 0;

    // A TrueType or OpenType font, by virtual path. The first one loaded also stands in for
    // characters the others lack.
    [[nodiscard]] virtual core::Result<void> load_font(std::string_view path) = 0;

    // An optional capability (ADR 0100): a font for characters the others lack, such as a
    // language's script, used whatever font family a style sheet names. By default it loads it as
    // load_font does, for backends that choose fonts only by family.
    [[nodiscard]] virtual core::Result<void> load_fallback_font(std::string_view path) {
        return load_font(path);
    }

    // An optional capability (ADR 0100): gives every element with a data-text attribute, such as
    // <button id="start" data-text="menu.start">Start</button>, the text `translate` returns for
    // the attribute's key, in documents loaded from now on and, through translate_documents, in
    // those loaded already. An empty function stops translating. Ignored by default.
    virtual void set_translator(std::function<std::string(std::string_view key)> /*translate*/) {}

    // Translates the data-text elements of every loaded document again, as after the language
    // changed. Does nothing without a translator, which is the default.
    virtual void translate_documents() {}

    // An optional capability (ADR 0107): whether the documents' language is written right to left,
    // such as Arabic, in documents loaded already and from now on. Their lines then run that way,
    // and their body gets the class dream_rtl, for style sheets to align and mirror what they lay
    // out. Text in such a script is in the right order either way. Ignored by default.
    virtual void set_right_to_left(bool /*right_to_left*/) {}

    // An optional capability (ADR 0102): multiplies the documents' own font size, their body's,
    // in documents loaded already and from now on. Text that inherits it or is sized in em grows,
    // with boxes sized in em, while sizes in dp stay. 1 is as the style sheets have it.
    virtual void set_text_scale(float /*scale*/) {}

    // An optional capability (ADR 0102): keeps an element where it is on the screen through the
    // changes made before the next update, such as another text size, so that pressing the same
    // place again finds it again. Call it before them. An element under the pointer stays under
    // it, however its size changes. The next update scrolls the box around the element that
    // scrolls, and where that isn't enough moves or shortens the box, which stays so until the
    // document is shown again or the interface's size changes. Returns false if there is no such
    // element or box, or the module can't, which is the default.
    virtual bool hold_in_place(DocumentHandle /*document*/, std::string_view /*element_id*/) {
        return false;
    }

    // Loads a document, hidden until shown. Paths inside it, such as style sheets and images, are
    // relative to it.
    [[nodiscard]] virtual core::Result<DocumentHandle> load_document(std::string_view path) = 0;

    virtual void show(DocumentHandle document) = 0;
    virtual void hide(DocumentHandle document) = 0;
    virtual void close(DocumentHandle document) = 0;
    [[nodiscard]] virtual bool is_visible(DocumentHandle document) const = 0;

    // Replaces an element's contents with plain text. Fails if there is no such element.
    [[nodiscard]] virtual core::Result<void> set_text(DocumentHandle document,
                                                      std::string_view element_id,
                                                      std::string_view text) = 0;

    // Adds or removes a class, for style sheets to react to.
    [[nodiscard]] virtual core::Result<void> set_class(DocumentHandle document,
                                                       std::string_view element_id,
                                                       std::string_view name, bool enabled) = 0;

    // An optional capability (ADR 0197): how much of an element and what is in it shows, from 0 to
    // 1, such as of a black one over the screen. Returns false without it, or without the element.
    virtual bool set_opacity(DocumentHandle /*document*/, std::string_view /*element_id*/,
                             float /*opacity*/) {
        return false;
    }

    // A form control's value, such as a slider's or a text field's.
    [[nodiscard]] virtual std::optional<std::string> value(DocumentHandle document,
                                                           std::string_view element_id) const = 0;

    // Sets a form control's value, such as a slider's, to show a saved setting. No Change event
    // follows, since the player didn't change it. Fails if there is no such element.
    [[nodiscard]] virtual core::Result<void> set_value(DocumentHandle document,
                                                       std::string_view element_id,
                                                       std::string_view value) = 0;

    // Returns true if the interface used the event, so the game can ignore it.
    virtual bool handle_event(const platform::Event& event) = 0;

    // Moves the focus to the nearest element that takes it the way asked, or changes the focused
    // control, such as a slider with Left and Right; Accept clicks the focused element. With
    // nothing focused in a visible document, the first step focuses as focus_first() does.
    // Returns true if the interface used it. Modules without focus return false.
    virtual bool navigate(Navigation step) = 0;

    // Unless an element of a visible document has the focus, gives it to the first that takes it,
    // in the frontmost visible document with one, marked as focused from a gamepad or keys, for
    // style sheets' :focus-visible. Returns whether an element has the focus.
    virtual bool focus_first() = 0;

    // Lays out and animates. Events from the input handled since the last update become
    // available from events().
    virtual void update(const FrameInfo& frame) = 0;

    [[nodiscard]] virtual std::span<const UiEvent> events() const = 0;

    // Whether the pointer is over, or holding, something in a visible document.
    [[nodiscard]] virtual bool wants_pointer() const = 0;

    // Whether a text field has focus, so typing belongs to the interface.
    [[nodiscard]] virtual bool wants_text() const = 0;

    // An optional capability (ADR 0104): the text field with the focus, where the last update laid
    // it out, for an on-screen keyboard. An inputmode attribute of "email" or "numeric", as in
    // HTML, says what it holds. Nothing by default, when a keyboard can't follow the field.
    [[nodiscard]] virtual std::optional<TextField> text_field() const {
        return std::nullopt;
    }

    // An optional capability (ADR 0104): gives an element the focus, marked as focused from a
    // gamepad. Returns false if there is none or it doesn't take it, which is the default.
    virtual bool focus(DocumentHandle /*document*/, std::string_view /*element_id*/) {
        return false;
    }

    // An optional capability (ADR 0104): takes the focus from whatever has it, as once a text
    // field is finished with. Does nothing by default.
    virtual void clear_focus() {}

    // The triangles for the current state. Valid until the next call to any other function.
    [[nodiscard]] virtual const DrawList& render() = 0;
};

} // namespace dream::ui
