# gettext's .po files, which translators' tools read and write (ADR 0098).
dream_add_module(localization po SOURCES src/po_catalog.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_localization_po_tests
        SOURCES
            tests/test_main.cpp
            tests/po_catalog_test.cpp
        LIBRARIES
            dream::module_localization_po
    )
endif()
