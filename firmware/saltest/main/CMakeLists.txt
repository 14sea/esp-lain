set(T ../../../tests)
idf_component_register(SRCS "saltest_main.c"
                       INCLUDE_DIRS "."
                       REQUIRES sal esp_timer
                       EMBED_TXTFILES ${T}/basics.lua ${T}/control.lua ${T}/functions.lua ${T}/tables.lua
                                      ${T}/strings.lua ${T}/gc.lua ${T}/syntax.lua ${T}/patterns.lua)
