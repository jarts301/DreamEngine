# Two rooms whose light was worked out beforehand, with reflections of the rooms and of the screen.
# See docs/guides/baked-light.md.
dream_add_feature_sample(rooms
    SOURCES src/rooms.cpp
    ASSETS assets ../assets ../assets_3d
    APPLICATION_ID org.dreamengine.rooms
    DISPLAY_NAME "Dream Rooms"
    NULL_PASS "frames=5 draws=[1-9][0-9]* rooms=2 baked=on"
    WARP
)
