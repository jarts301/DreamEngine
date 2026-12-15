# Snapshots of the host's world, sent as changes from what each guest confirmed (ADR 0115).
dream_add_module(net_replication snapshot SOURCES src/snapshot_replication.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_net_replication_snapshot_tests
        SOURCES
            tests/test_main.cpp
            tests/snapshot_replication_test.cpp
        LIBRARIES
            dream::module_net_replication_snapshot
    )
endif()
