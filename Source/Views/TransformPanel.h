#pragma once

#include <JuceHeader.h>

#include "engine/world.h"
#include "Interaction/EditorInteraction.h"

namespace ce {

// SC4: numeric position/rotation/scale editors for whichever entity is
// selected in HierarchyPanel. Reads/writes scene::Transform directly
// against the same World the render thread iterates every frame -- same
// RegistryMutex discipline as HierarchyPanel (see World's own header
// comment for why that lock exists and who else has to use it). Rotation
// is edited in degrees (friendlier than radians) and converted at the
// read/write boundary; storage stays radians to match
// scene::Transform::eulerRotationRadians.
//
// Respects scene::SceneFlags::locked: editors are disabled while the
// selected entity is locked, consistent with "locked means can't be
// changed in the editor" already enforced for hierarchy reparenting.
class TransformPanel final : public juce::Component {
public:
    TransformPanel(engine::World& world, interaction::EditorInteraction& interactions);

    void SetSelectedEntity(entt::entity entity);

    // Re-reads the selected entity's Transform/lock state and refreshes
    // the displayed values -- called every timer tick from MainComponent,
    // same as HierarchyPanel::Refresh(). Skips the read while a slider is
    // actively being dragged so a concurrent Refresh() can't fight the
    // user's own in-progress edit.
    void Refresh();

    void resized() override;
    void paint(juce::Graphics& g) override;

    // Computed, not fixed -- a selected entity without an Animator (no
    // Skeleton/clips) or without any attached Pods genuinely has nothing
    // to show in those rows, so they take zero space rather than a
    // reserved blank gap. Mirrors PhysicsPropertiesPanel::PreferredHeight's
    // existing pattern; matches whatever resized() actually lays out
    // (both consult the same hasAnimator_/hasBehaviors_/hasSelection_
    // members, set together in Refresh()).
    int PreferredHeight() const;

private:
    void PushToRegistry();
    bool AnySliderBeingDragged() const;
    void SetEditorsVisible(bool visible);
    void RefreshModeButtons();
    void PushSnapSettings();

    // AI5: shows Play/Pause for the selected entity's scene::Animator, if
    // it has one -- separate visibility from SetEditorsVisible above,
    // since an entity can have a Transform (editable) without a Skeleton/
    // Animator (nothing to play).
    void TogglePlayback();
    void OnClipSelected();
    void SetAnimationControlsVisible(bool visible);

    // Animation Control plan Phase 3: shown whenever the selected entity
    // has at least one attached Pod (scene::BehaviorAttachments), separate
    // visibility again from both SetEditorsVisible and
    // SetAnimationControlsVisible -- an entity can have Pods with no
    // Animator (a door's behavior, say) or an Animator with no Pods.
    void ToggleBehaviorPaused();
    void SetBehaviorPauseControlsVisible(bool visible);

    engine::World& world_;
    interaction::EditorInteraction& interactions_;
    entt::entity selectedEntity_ = entt::null;
    bool locked_ = false;
    // Set together in Refresh() (and cleared together whenever there's no
    // selection) -- PreferredHeight() and resized() both consult these
    // instead of each independently re-deriving "does this row apply,"
    // which is what let them silently disagree before (resized() skipped
    // painting a hidden row's content but still reserved its space,
    // because kPreferredHeight was a fixed constant that never asked).
    bool hasSelection_ = false;
    bool hasAnimator_ = false;
    bool hasBehaviors_ = false;

    juce::Label titleLabel_{ {}, "Transform" };
    juce::Label noSelectionLabel_{ {}, "No entity selected" };

    // GizmoMode is one-shot state, not per-selected-entity, so these stay
    // visible/enabled regardless of SetEditorsVisible below -- you pick a
    // mode/space/snap setting before or between selections, not just while
    // something's selected.
    juce::TextButton moveModeButton_{ "Move" };
    juce::TextButton scaleModeButton_{ "Scale" };
    juce::TextButton rotateModeButton_{ "Rotate" };
    juce::TextButton spaceToggleButton_{ "World" };

    juce::ToggleButton gridSnapToggle_{ "Grid snap (cm)" };
    juce::Slider gridSnapSlider_{ juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::ToggleButton angleSnapToggle_{ "Angle snap (deg)" };
    juce::Slider angleSnapSlider_{ juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::ToggleButton surfaceSnapToggle_{ "Surface snap (free move rests on what is under the pointer)" };

    juce::Label positionLabel_{ {}, "Position (X / Y / Z)" };
    juce::Slider positionXSlider_{ juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Slider positionYSlider_{ juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Slider positionZSlider_{ juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };

    juce::Label rotationLabel_{ {}, "Rotation deg (X / Y / Z)" };
    juce::Slider rotationXSlider_{ juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Slider rotationYSlider_{ juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Slider rotationZSlider_{ juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };

    juce::Label scaleLabel_{ {}, "Scale (X / Y / Z)" };
    juce::Slider scaleXSlider_{ juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Slider scaleYSlider_{ juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Slider scaleZSlider_{ juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };

    // AI5/AI6: only visible when the selected entity has a scene::Animator
    // with at least one clip. clipSelector_ lists every clip on the
    // Animator (AI6's timeline slicing can produce more than one); picking
    // a different one resets playback to that clip's start, paused.
    juce::Label animationLabel_{ {}, "Animation" };
    juce::ComboBox clipSelector_;
    juce::TextButton playPauseButton_{ "Play" };
    juce::StringArray lastShownClipNames_; // avoids rebuilding clipSelector_'s items every 30Hz Refresh() tick.

    // Animation Control plan Phase 3: freezes this entity's own attached
    // Pods (scene::BehaviorPaused) without affecting the rest of the
    // world or this entity's own animation playback -- see
    // Components.h's BehaviorPaused comment for the full reasoning.
    juce::ToggleButton behaviorPausedToggle_{ "Pause Behavior (Pods)" };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TransformPanel)
};

} // namespace ce
