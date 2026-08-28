#include "ValueSlider.h"

//==============================================================================
ValueSlider::ValueSlider()
{
    // Off by default, and it is what frees the double-click: with the value box
    // read-only, a click on the bar is a drag and nothing else. Text entry is
    // switched back on for exactly as long as the editor is open.
    setTextBoxIsEditable (false);
}

void ValueSlider::followParameterDefault (juce::AudioProcessorValueTreeState& apvts,
                                          const juce::String& parameterId)
{
    if (auto* parameter = apvts.getParameter (parameterId))
        setDoubleClickReturnValue (true, parameter->convertFrom0to1 (parameter->getDefaultValue()));
}

//==============================================================================
void ValueSlider::mouseDown (const juce::MouseEvent& event)
{
    if (event.mods.isPopupMenu())
    {
        juce::PopupMenu menu;
        menu.addItem (1, "Type a value...");
        menu.addItem (2, "Reset to default", isDoubleClickReturnEnabled());

        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
                            [safeThis = juce::Component::SafePointer<ValueSlider> (this)] (int choice)
                            {
                                if (safeThis == nullptr)
                                    return;

                                if (choice == 1)
                                    safeThis->beginTextEntry();
                                else if (choice == 2)
                                    safeThis->setValue (safeThis->getDoubleClickReturnValue(),
                                                        juce::sendNotificationSync);
                            });

        return;
    }

    juce::Slider::mouseDown (event);
}

void ValueSlider::beginTextEntry()
{
    auto* textBox = findTextBox();

    if (textBox == nullptr)
        return;

    // showTextBox() asserts on a read-only slider, so editing is enabled for the
    // life of the editor and taken away again the moment it closes - otherwise
    // single-click editing comes back and eats the double-click.
    setTextBoxIsEditable (true);

    textBox->onEditorHide = [this] { setTextBoxIsEditable (false); };

    showTextBox();
}

juce::Label* ValueSlider::findTextBox() const
{
    // The Slider owns its value box as a child and does not hand it out. It is
    // the only Label a Slider ever parents, so this cannot pick up anything else.
    for (auto* child : getChildren())
        if (auto* label = dynamic_cast<juce::Label*> (child))
            return label;

    return nullptr;
}
