# Text fields (ADR 0104): a card to fill in with the system's keyboard on phones and tablets, or
# the engine's own with a gamepad.
dream_add_feature_sample(text_fields
    SOURCES src/text_fields.cpp
    ASSETS assets ../assets "${DREAM_SETTINGS_MENU_ASSETS}"
    APPLICATION_ID org.dreamengine.text_fields
    DISPLAY_NAME "Dream Text Fields"
    NULL_PASS "frames=[0-9]+ draws=[1-9][0-9]* changes=1 name=Ana"
    WARP
)
